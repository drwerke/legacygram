#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Fake multi-DC Telegram login server for the C client (core/tgl_client.*), written from the spec only.

* Own small schema-driven TL encoder/decoder (reads schema/api.tl). Every request is decoded strictly:
  unknown constructors, unknown flag bits, missing/extra fields and trailing bytes are violations.
* MTProto 2.0 transport/handshake/encryption reuse the primitives of tests/mtproto_server.py.
* DC n listens on base_port + n. Auth keys and login state persist per DC for the lifetime of the server.
* Login API: auth.sendCode/resendCode/cancelCode/signIn/signUp/checkPassword/logOut, account.getPassword,
  users.getUsers, help.getConfig, with real server-side SRP (https://core.telegram.org/api/srp).
* Fault injection (add_fault) and response packaging (wrap) for the hostile scenarios.

Every protocol infringement of the client lands in server.violations.
"""
import hashlib
import os
import random
import re
import socket
import struct
import sys
import threading
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import mtproto_server as ms  # noqa: E402

LAYER = 237
SCHEMA_PATH = os.path.join(ROOT, 'schema', 'api.tl')

# Real Telegram 2048-bit safe prime (same bytes as tgl_known_prime in core/tgl_crypto.c).
TG_PRIME = int(
    'c71caeb9c6b1c9048e6c522f70f13f73980d40238e3e21c14934d037563d930f'
    '48198a0aa7c14058229493d22530f4dbfa336f6e0ac925139543aed44cce7c37'
    '20fd51f69458705ac68cd4fe6b6b13abdc9746512969328454f18faf8c595f64'
    '2477fe96bb2a941d5bcd1d4ac8cc49880708fa9b378e3c4f3a9060bee67cf9a4'
    'a4a695811051907e162753b56b0f6b410dba74d8a84b2a14b3144e0ef1284754'
    'fd17ed950d5965b4b9dd46582db1178d169c6bc465b0d6ff9ca3928fef5b9ae4'
    'e418fc15e83ebea0f87fa9ff5eed70050ded2849f47bf959d956850ce929851f'
    '0d8115f635b105ee2e4e15d04b2454bf6f4fadf034b10403119cd8e3b92fcc5b', 16)
SRP_G = 3
P_BYTES = TG_PRIME.to_bytes(256, 'big')

C_RPC_RESULT, C_RPC_ERROR, C_GZIP = ms.C_RPC_RESULT, ms.C_RPC_ERROR, ms.C_GZIP
C_CONTAINER, C_MSGS_ACK, C_NEW_SESSION = ms.C_CONTAINER, ms.C_MSGS_ACK, ms.C_NEW_SESSION
C_PING, C_PING_DD, C_PONG = ms.C_PING, ms.C_PING_DD, ms.C_PONG
C_BAD_SALT, C_BAD_MSG, C_VECTOR = ms.C_BAD_SALT, ms.C_BAD_MSG, ms.C_VECTOR
p32, p64, pi32, tl_bytes = ms.p32, ms.p64, ms.pi32, ms.tl_bytes

TRANSPORT_ERR_404 = -404


class TLError(Exception):
    pass


class RpcError(Exception):
    def __init__(self, code, msg):
        Exception.__init__(self, '%d %s' % (code, msg))
        self.code, self.msg = code, msg


# ======================================================================== TL schema
class Ctor:
    def __init__(self, name, cid, params, rtype, is_func):
        self.name, self.id, self.params, self.rtype, self.is_func = name, cid, params, rtype, is_func


PRIMS = ('int', 'long', 'double', 'string', 'bytes', 'int128', 'int256')


def parse_type(s):
    m = re.match(r'^(\w+)\.(\d+)\?(.+)$', s)
    if m:
        return ('flag', m.group(1), int(m.group(2)), parse_type(m.group(3)))
    if s == '#':
        return ('flags',)
    if s == '!X':
        return ('query',)
    m = re.match(r'^([Vv])ector<(.+)>$', s)
    if m:
        return ('vec', parse_type(m.group(2)), m.group(1) == 'V')
    if s in PRIMS:
        return ('prim', s)
    if s == 'true':
        return ('true',)
    if s == 'Bool':
        return ('bool',)
    if re.match(r'^[\w.]+$', s):
        return ('obj', s)
    raise TLError('cannot parse type %r' % s)


class Rd:
    """Strict TL reader."""
    def __init__(self, d):
        self.d, self.o = d, 0

    def left(self):
        return len(self.d) - self.o

    def raw(self, n):
        if n < 0 or self.o + n > len(self.d):
            raise TLError('read past the end')
        r = self.d[self.o:self.o + n]
        self.o += n
        return r

    def u32(self):
        return struct.unpack('<I', self.raw(4))[0]

    def i32(self):
        return struct.unpack('<i', self.raw(4))[0]

    def i64(self):
        return struct.unpack('<q', self.raw(8))[0]

    def u64(self):
        return struct.unpack('<Q', self.raw(8))[0]

    def string(self):
        b = self.raw(1)[0]
        if b < 254:
            n, hdr = b, 1
        elif b == 254:
            n, hdr = int.from_bytes(self.raw(3), 'little'), 4
            if n < 254:
                raise TLError('long string header used for a short string')
        else:
            raise TLError('string length prefix 0xff')
        s = self.raw(n)
        pad = self.raw(-(hdr + n) % 4)
        if pad != b'\0' * len(pad):
            raise TLError('non-zero string padding')
        return s


class Schema:
    def __init__(self, path=SCHEMA_PATH):
        self.by_name, self.by_id = {}, {}
        self.types = {}
        is_func = False
        with open(path, encoding='utf-8') as f:
            for line in f:
                line = line.strip()
                if line.startswith('---functions---'):
                    is_func = True
                    continue
                if line.startswith('---types---'):
                    is_func = False
                    continue
                if not line or line.startswith('//'):
                    continue
                m = re.match(r'^([\w.]+)#([0-9a-f]+)\s*(.*?)\s*=\s*([^;=]+?)\s*;$', line)
                if not m:
                    raise TLError('schema line not understood: ' + line[:80])
                name, cid, rest, rtype = m.group(1), int(m.group(2), 16), m.group(3), m.group(4)
                if name == 'vector':
                    continue
                params = []
                for tok in rest.split():
                    if tok.startswith('{'):
                        continue
                    pn, pt = tok.split(':', 1)
                    params.append((pn, parse_type(pt)))
                c = Ctor(name, cid, params, rtype, is_func)
                key = ('F' if is_func else 'C', name)
                self.by_name[key] = c
                self.by_id[(is_func, cid)] = c
                if not is_func:
                    self.types.setdefault(rtype, []).append(name)

    def ctor(self, name):
        return self.by_name[('C', name)]

    def func(self, name):
        return self.by_name[('F', name)]

    # ---- encode
    def enc_prim(self, kind, v):
        if kind == 'int':
            if not isinstance(v, int) or isinstance(v, bool) or not -2**31 <= v < 2**31:
                raise TLError('bad int %r' % (v,))
            return struct.pack('<i', v)
        if kind == 'long':
            if not isinstance(v, int) or isinstance(v, bool) or not -2**63 <= v < 2**63:
                raise TLError('bad long %r' % (v,))
            return struct.pack('<q', v)
        if kind == 'double':
            return struct.pack('<d', float(v))
        if kind == 'string':
            if isinstance(v, str):
                v = v.encode('utf-8')
            return tl_bytes(bytes(v))
        if kind == 'bytes':
            if not isinstance(v, (bytes, bytearray)):
                raise TLError('bytes expected, got %r' % type(v))
            return tl_bytes(bytes(v))
        if kind == 'int128':
            if len(v) != 16:
                raise TLError('int128 length')
            return bytes(v)
        if kind == 'int256':
            if len(v) != 32:
                raise TLError('int256 length')
            return bytes(v)
        raise TLError(kind)

    def enc(self, t, v):
        k = t[0]
        if k == 'prim':
            return self.enc_prim(t[1], v)
        if k == 'bool':
            return p32(0x997275b5 if v else 0xbc799737)
        if k == 'vec':
            if not isinstance(v, (list, tuple)):
                raise TLError('vector expects a list')
            out = (p32(C_VECTOR) if t[2] else b'') + p32(len(v))
            return out + b''.join(self.enc(t[1], x) for x in v)
        if k == 'obj':
            if not isinstance(v, dict):
                raise TLError('object %s expects a dict, got %r' % (t[1], v))
            c = self.ctor(v['_'])
            if c.rtype != t[1]:
                raise TLError('constructor %s is a %s, not a %s' % (c.name, c.rtype, t[1]))
            return p32(c.id) + self.enc_body(c, v)
        if k == 'query':
            return self.enc_call(v)
        raise TLError('cannot encode %r' % (t,))

    def enc_call(self, v):
        c = self.func(v['_'])
        return p32(c.id) + self.enc_body(c, v)

    def enc_body(self, c, v):
        known = {'_'} | {pn for pn, pt in c.params if pt[0] != 'flags'}
        extra = set(v) - known
        if extra:
            raise TLError('%s: unknown fields %s' % (c.name, sorted(extra)))
        flags = {}
        for pn, pt in c.params:
            if pt[0] == 'flag':
                present = v.get(pn) is not None and not (pt[3][0] == 'true' and v.get(pn) is False)
                prev = flags.setdefault((pt[1], pt[2]), present)
                if prev != present:
                    raise TLError('%s: fields sharing %s.%d are not all present/absent' % (c.name, pt[1], pt[2]))
        fv = {}
        for (fn, bit), pr in flags.items():
            if pr:
                fv[fn] = fv.get(fn, 0) | (1 << bit)
        out = b''
        for pn, pt in c.params:
            if pt[0] == 'flags':
                out += p32(fv.get(pn, 0))
            elif pt[0] == 'flag':
                if v.get(pn) is not None and not (pt[3][0] == 'true' and v.get(pn) is False):
                    if pt[3][0] != 'true':
                        out += self.enc(pt[3], v[pn])
            else:
                if pn not in v:
                    raise TLError('%s: missing field %s' % (c.name, pn))
                out += self.enc(pt, v[pn])
        return out

    def enc_result(self, rtype, v):
        return self.enc(parse_type(rtype), v)

    # ---- decode
    def dec_prim(self, kind, r):
        if kind == 'int':
            return r.i32()
        if kind == 'long':
            return r.i64()
        if kind == 'double':
            return struct.unpack('<d', r.raw(8))[0]
        if kind == 'string':
            try:
                return r.string().decode('utf-8')
            except UnicodeDecodeError:
                raise TLError('string is not valid UTF-8')
        if kind == 'bytes':
            return r.string()
        if kind == 'int128':
            return r.raw(16)
        return r.raw(32)

    def dec(self, t, r):
        k = t[0]
        if k == 'prim':
            return self.dec_prim(t[1], r)
        if k == 'bool':
            x = r.u32()
            if x not in (0x997275b5, 0xbc799737):
                raise TLError('bad Bool %08x' % x)
            return x == 0x997275b5
        if k == 'vec':
            if t[2] and r.u32() != C_VECTOR:
                raise TLError('vector constructor expected')
            n = r.u32()
            if n > r.left():
                raise TLError('vector count %d exceeds the data' % n)
            return [self.dec(t[1], r) for _ in range(n)]
        if k == 'obj':
            cid = r.u32()
            c = self.by_id.get((False, cid))
            if c is None:
                raise TLError('unknown constructor %08x for type %s' % (cid, t[1]))
            if c.rtype != t[1]:
                raise TLError('constructor %s is a %s, expected %s' % (c.name, c.rtype, t[1]))
            return self.dec_body(c, r)
        if k == 'query':
            return self.dec_call(r)
        raise TLError('cannot decode %r' % (t,))

    def dec_call(self, r):
        cid = r.u32()
        c = self.by_id.get((True, cid))
        if c is None:
            raise TLError('unknown function %08x' % cid)
        return self.dec_body(c, r)

    def dec_body(self, c, r):
        out = {'_': c.name}
        fv, used = {}, {}
        for pn, pt in c.params:
            if pt[0] == 'flags':
                fv[pn] = r.u32()
                used[pn] = 0
            elif pt[0] == 'flag':
                used[pt[1]] |= 1 << pt[2]
                if fv[pt[1]] >> pt[2] & 1:
                    out[pn] = True if pt[3][0] == 'true' else self.dec(pt[3], r)
            else:
                out[pn] = self.dec(pt, r)
        for fn, val in fv.items():
            if val & ~used[fn]:
                raise TLError('%s: unknown flag bits %#x in %s' % (c.name, val & ~used[fn], fn))
        return out

    def decode_call(self, data):
        r = Rd(data)
        v = self.dec_call(r)
        if r.left():
            raise TLError('%d trailing bytes after %s' % (r.left(), v['_']))
        return v

    def decode_result(self, rtype, data):
        r = Rd(data)
        v = self.dec(parse_type(rtype), r)
        if r.left():
            raise TLError('trailing bytes')
        return v


# ======================================================================== SRP
def H(*a):
    return hashlib.sha256(b''.join(a)).digest()


def SH(data, salt):
    return H(salt, data, salt)


def PH1(pw, s1, s2):
    return SH(SH(pw, s1), s2)


def PH2(pw, s1, s2):
    return SH(hashlib.pbkdf2_hmac('sha512', PH1(pw, s1, s2), s1, 100000), s2)


def pad256(x):
    return x.to_bytes(256, 'big')


def srp_verifier(pw, s1, s2, p=TG_PRIME, g=SRP_G):
    return pow(g, int.from_bytes(PH2(pw, s1, s2), 'big'), p)


def srp_k(p=TG_PRIME, g=SRP_G):
    return int.from_bytes(H(pad256(p), pad256(g)), 'big')


def srp_server_B(v, b, p=TG_PRIME, g=SRP_G):
    return (srp_k(p, g) * v + pow(g, b, p)) % p


def srp_check(A_bytes, M1, v, b, B, s1, s2, p=TG_PRIME, g=SRP_G):
    """Server side verification of M1. Returns (ok, reason)."""
    if len(A_bytes) != 256:
        return False, 'A has %d bytes, expected 256' % len(A_bytes)
    if len(M1) != 32:
        return False, 'M1 has %d bytes' % len(M1)
    A = int.from_bytes(A_bytes, 'big')
    if not (1 < A < p - 1):
        return False, 'A out of range'
    u = int.from_bytes(H(A_bytes, pad256(B)), 'big')
    S = pow(A * pow(v, u, p) % p, b, p)
    K = H(pad256(S))
    pg = bytes(x ^ y for x, y in zip(H(pad256(p)), H(pad256(g))))
    exp = H(pg, H(s1), H(s2), A_bytes, pad256(B), K)
    return exp == M1, 'M1 mismatch'


# ======================================================================== server state
class KeyRec:
    def __init__(self, dc, key, salt):
        self.dc, self.key, self.salt = dc, key, salt
        self.key_id = struct.unpack('<Q', ms.sha1(key)[-8:])[0]
        self.user_id = None
        self.revoked = None       # 401 error text applied to every call except help.getConfig
        self.pw_phone = None      # phone waiting for 2FA on this key
        self.signup = None        # (phone, hash) waiting for auth.signUp
        self.srp = None           # (srp_id, b, B)
        self.sessions = {}


class Account:
    def __init__(self, phone, uid, home, first, last, username, password, hint, registered, code):
        self.phone, self.uid, self.home = phone, uid, home
        self.first, self.last, self.username = first, last, username
        self.password, self.hint, self.registered, self.code = password, hint, registered, code
        if password is not None:
            self.s1, self.s2 = os.urandom(40), os.urandom(40)
            self.v = srp_verifier(password.encode('utf-8'), self.s1, self.s2)


class CodeRec:
    def __init__(self, phone, h, code, dc, ctype):
        self.phone, self.hash, self.code, self.dc, self.ctype = phone, h, code, dc, ctype
        self.resends, self.cancelled, self.expired, self.bad_tries = 0, False, False, 0


def default_code_type(srv, acct, n):
    """n = 0 for sendCode, k for the k-th resend: (type, next_type, timeout)."""
    if n == 0:
        return ({'_': 'auth.sentCodeTypeApp', 'length': 5}, {'_': 'auth.codeTypeSms'}, 60)
    return ({'_': 'auth.sentCodeTypeSms', 'length': 5}, None, None)


class Fault:
    def __init__(self, stage, method, dc, action, skip, times):
        self.stage, self.method, self.dc, self.action, self.skip, self.times = stage, method, dc, action, skip, times


class LoginServer:
    N_DCS = 5

    def __init__(self, rsa, api_id, api_hash, default_home=2):
        self.rsa, self.api_id, self.api_hash = rsa, api_id, api_hash
        self.schema = SCHEMA
        self.default_home = default_home
        self.accounts = {}
        self.codes = {}
        self.keys = {}
        self.violations, self.notes = [], []
        self.calls = []                  # (dc, method, request dict)
        self.handshakes = {d: 0 for d in range(1, self.N_DCS + 1)}
        self.connections = {d: 0 for d in range(1, self.N_DCS + 1)}
        self.faults = []
        self.wrap = set()                # gzip, gzip_outer, container, noise
        self.code_type_fn = default_code_type
        self.resend_new_hash = False
        self.sendcode_any_dc = False     # sendCode never migrates; signIn then gives USER_MIGRATE_X
        self.api_id_invalid = False
        self.drop_after_init = 0         # close idle connections right after answering the first call (n times)
        self.first_getuser_user = None
        self.expect_email_verification = True
        self.srp_override = None         # fn(acct) -> dict of account.password overrides
        self.user_extra = {}
        self.salt_wrong_first = False
        self.rnd = random.SystemRandom()
        self.lock = threading.RLock()
        self.next_uid = 7000000000 + self.rnd.randrange(10 ** 6)
        self.base, self.listeners, self._stop = None, [], False
        self.threads = []
        self.conns = []
        self.live = 0                    # connections whose thread has not finished yet
        self.all_keys = []

    # ---- configuration helpers
    def add_account(self, phone, home=2, first='Mario', last='Rossi', username='mrossi', password=None,
                    hint=None, registered=True, code=None):
        with self.lock:
            self.next_uid += 17
            if code is None:
                while True:
                    code = '%05d' % self.rnd.randrange(10000, 99999)
                    if code not in str(self.next_uid) + phone:
                        break
            a = Account(phone, self.next_uid, home, first, last, username, password, hint, registered, code)
            self.accounts[phone] = a
            return a

    def add_fault(self, method, action, dc=None, skip=0, times=1, stage='call'):
        with self.lock:
            self.faults.append(Fault(stage, method, dc, action, skip, times))

    def take_fault(self, stage, dc, method):
        with self.lock:
            for f in self.faults:
                if f.stage == stage and f.method in (method, '*') and f.dc in (None, dc) and f.times > 0:
                    if f.skip > 0:
                        f.skip -= 1
                        continue
                    f.times -= 1
                    return f.action
        return None

    def forget_keys(self, dc=None):
        with self.lock:
            for k in [k for k in self.keys if dc in (None, k[0])]:
                del self.keys[k]

    def revoke(self, dc, text='AUTH_KEY_UNREGISTERED'):
        with self.lock:
            for (d, _), k in self.keys.items():
                if d == dc:
                    k.revoked = text

    def calls_of(self, method, dc=None):
        return [c for c in self.calls if c[1] == method and dc in (None, c[0])]

    def violation(self, msg):
        with self.lock:
            self.violations.append(msg)

    def key_ids(self, dc):
        return sorted(k.key_id for (d, _), k in self.keys.items() if d == dc)

    def wait_quiet(self, timeout=10):
        """Waits until every connection has been read to its end. A client that has exited may have left a last packet (acks)
        in the socket: a fault armed before it is read would be spent on it and never reach the next run."""
        end = time.time() + timeout
        while time.time() < end:
            with self.lock:
                if self.live == 0:
                    return True
            time.sleep(0.005)
        return False

    # ---- lifecycle
    def start(self):
        for _ in range(200):
            base = random.randrange(20000, 60000)
            socks = []
            try:
                for d in range(1, self.N_DCS + 1):
                    s = socket.socket()
                    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                    s.bind(('127.0.0.1', base + d))
                    s.listen(8)
                    socks.append(s)
            except OSError:
                for s in socks:
                    s.close()
                continue
            self.base, self.listeners = base, socks
            for d, s in enumerate(socks, 1):
                t = threading.Thread(target=self._accept, args=(s, d), daemon=True)
                t.start()
            return base
        raise RuntimeError('no free port range')

    def stop(self):
        self._stop = True
        for s in self.listeners:
            try:
                s.close()
            except OSError:
                pass
        for c in list(self.conns):
            try:
                c.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            try:
                c.close()
            except OSError:
                pass

    def _accept(self, ls, dc):
        while not self._stop:
            try:
                s, _ = ls.accept()
            except OSError:
                return
            s.settimeout(45)
            with self.lock:
                self.conns.append(s)
                self.connections[dc] += 1
                self.live += 1
            threading.Thread(target=self._serve, args=(Conn(self, s, dc),), daemon=True).start()

    def _serve(self, conn):
        try:
            conn.run()
        finally:
            with self.lock:
                self.live -= 1

    # ---- builders
    def user_dict(self, acct, extra=True):
        u = {'_': 'user', 'self': True, 'id': acct.uid, 'access_hash': self.rnd.randrange(1, 2 ** 62),
             'first_name': acct.first, 'phone': acct.phone}
        if acct.last:
            u['last_name'] = acct.last
        if acct.username:
            u['username'] = acct.username
        if extra:
            u.update({'premium': True, 'verified': True, 'lang_code': 'it',
                      'photo': {'_': 'userProfilePhoto', 'has_video': True, 'photo_id': 12345, 'dc_id': acct.home,
                                'stripped_thumb': b'\x01\x08\x08\xa1\xb2\xc3'},
                      'status': {'_': 'userStatusOnline', 'expires': int(time.time()) + 300},
                      'emoji_status': {'_': 'emojiStatus', 'document_id': 99, 'until': int(time.time()) + 9999},
                      'usernames': [{'_': 'username', 'active': True, 'editable': True, 'username': acct.username or 'x'}],
                      'color': {'_': 'peerColor', 'color': 5, 'background_emoji_id': 77},
                      'profile_color': {'_': 'peerColor', 'color': 2},
                      'stories_max_id': {'_': 'recentStory', 'max_id': 4},
                      'restriction_reason': [{'_': 'restrictionReason', 'platform': 'all', 'reason': 'x', 'text': 'y'}],
                      'restricted': True, 'bot_nochats': False, 'contact_require_premium': True,
                      'send_paid_messages_stars': 5})
        u.update(self.user_extra)
        return u

    def authorization(self, acct):
        return {'_': 'auth.authorization', 'tmp_sessions': 100, 'user': self.user_dict(acct)}

    def config(self, dc):
        now = int(time.time())
        opts = []
        for i in range(1, self.N_DCS + 1):
            opts.append({'_': 'dcOption', 'id': i, 'ip_address': '127.0.0.1', 'port': self.base + i})
            opts.append({'_': 'dcOption', 'ipv6': True, 'id': i, 'ip_address': '2001:db8::%d' % i, 'port': 443})
            opts.append({'_': 'dcOption', 'media_only': True, 'id': i, 'ip_address': '192.0.2.%d' % i, 'port': 443})
        opts.append({'_': 'dcOption', 'tcpo_only': True, 'static': True, 'id': 2, 'ip_address': '192.0.2.99',
                     'port': 443, 'secret': os.urandom(17)})
        c = {'_': 'config', 'default_p2p_contacts': True, 'preload_featured_stickers': True, 'revoke_pm_inbox': True,
             'date': now, 'expires': now + 3600, 'test_mode': False, 'this_dc': dc, 'dc_options': opts,
             'dc_txt_domain_name': 'tms.example.invalid', 'chat_size_max': 200, 'megagroup_size_max': 200000,
             'forwarded_count_max': 100, 'online_update_period_ms': 120000, 'offline_blur_timeout_ms': 5000,
             'offline_idle_timeout_ms': 30000, 'online_cloud_timeout_ms': 300000, 'notify_cloud_delay_ms': 30000,
             'notify_default_delay_ms': 1500, 'push_chat_period_ms': 60000, 'push_chat_limit': 2,
             'edit_time_limit': 172800, 'revoke_time_limit': 2147483647, 'revoke_pm_time_limit': 2147483647,
             'rating_e_decay': 2419200, 'stickers_recent_limit': 200, 'channels_read_media_period': 604800,
             'tmp_sessions': 100, 'call_receive_timeout_ms': 20000, 'call_ring_timeout_ms': 90000,
             'call_connect_timeout_ms': 30000, 'call_packet_timeout_ms': 10000,
             'me_url_prefix': 'https://t.example.invalid/', 'autoupdate_url_prefix': 'https://u.example.invalid/',
             'gif_search_username': 'gif', 'venue_search_username': 'foursquare', 'img_search_username': 'bing',
             'static_maps_provider': '', 'caption_length_max': 1024, 'message_length_max': 4096, 'webfile_dc_id': 4,
             'suggested_lang_code': 'it', 'lang_pack_version': 1, 'base_lang_pack_version': 1,
             'reactions_default': {'_': 'reactionEmoji', 'emoticon': '\U0001F44D'}, 'autologin_token': 'tok'}
        return c

    def password_result(self, acct, key):
        base_new = {'_': 'passwordKdfAlgoSHA256SHA256PBKDF2HMACSHA512iter100000SHA256ModPow',
                    'salt1': os.urandom(40), 'salt2': os.urandom(16), 'g': SRP_G, 'p': P_BYTES}
        res = {'_': 'account.password', 'new_algo': base_new,
               'new_secure_algo': {'_': 'securePasswordKdfAlgoPBKDF2HMACSHA512iter100000', 'salt': os.urandom(8)},
               'secure_random': os.urandom(32)}
        if acct is not None and acct.password is not None:
            b = int.from_bytes(os.urandom(256), 'big')
            B = srp_server_B(acct.v, b)
            sid = self.rnd.randrange(1, 2 ** 62)
            key.srp = (sid, b, B)
            res.update({'has_password': True, 'has_recovery': True, 'srp_id': sid, 'srp_B': pad256(B),
                        'current_algo': {'_': 'passwordKdfAlgoSHA256SHA256PBKDF2HMACSHA512iter100000SHA256ModPow',
                                         'salt1': acct.s1, 'salt2': acct.s2, 'g': SRP_G, 'p': P_BYTES}})
            if acct.hint:
                res['hint'] = acct.hint
        if self.srp_override:
            res = self.srp_override(res, acct)
        return res


SCHEMA = Schema()


# ======================================================================== connection
class Conn:
    def __init__(self, srv, sock, dc):
        self.srv, self.sock, self.dc = srv, sock, dc
        self.got_hdr = False
        self.pending_pkt = None
        self.last_srv_id = 0
        self.last_cli_unenc = 0
        self.key = None
        self.fresh = False
        self.srv_seq = 0
        self.rejected = set()
        self.idle_drop = False

    # ---- transport
    def recv_exact(self, n):
        buf = b''
        while len(buf) < n:
            c = self.sock.recv(n - len(buf))
            if not c:
                raise EOFError
            buf += c
        return buf

    def recv_packet(self):
        if self.pending_pkt is not None:
            pkt, self.pending_pkt = self.pending_pkt, None
            return pkt
        if not self.got_hdr:
            if self.recv_exact(1) != b'\xef':
                raise ms.ClientViolation('abridged: first byte != 0xef')
            self.got_hdr = True
        b = self.recv_exact(1)[0]
        if b >= 0x7f:
            if b != 0x7f:
                raise ms.ClientViolation('abridged: length prefix %#x' % b)
            words = int.from_bytes(self.recv_exact(3), 'little')
            if words < 0x7f:
                raise ms.ClientViolation('abridged: length %d in long form' % words)
        else:
            words = b
        if words == 0 or words > (1 << 22):
            raise ms.ClientViolation('abridged: absurd length %d words' % words)
        return self.recv_exact(words * 4)

    def send_packet(self, data):
        w = len(data) // 4
        hdr = bytes([w]) if w < 0x7f else b'\x7f' + w.to_bytes(3, 'little')
        self.sock.sendall(hdr + data)

    def srv_msg_id(self, mod=1):
        t = time.time()
        mid = (int(t) << 32) | (int((t - int(t)) * (1 << 30)) << 2)
        mid = (mid & ~3) | mod
        if mid <= self.last_srv_id:
            mid = ((self.last_srv_id + 4) & ~3) | mod
            if mid <= self.last_srv_id:
                mid += 4
        self.last_srv_id = mid
        return mid

    def send_unenc(self, data):
        self.send_packet(p64(0) + p64(self.srv_msg_id(1)) + p32(len(data)) + data)

    def recv_unenc(self):
        pkt = self.recv_packet()
        if len(pkt) == 4:
            raise ms.ClientViolation('4-byte packet from the client')
        if len(pkt) < 20 or pkt[:8] != b'\0' * 8:
            raise ms.ClientViolation('bad unencrypted packet')
        mid, ln = struct.unpack('<QI', pkt[8:20])
        if ln != len(pkt) - 20 or ln % 4:
            raise ms.ClientViolation('message_data_length %d vs packet %d' % (ln, len(pkt) - 20))
        if mid % 4 or mid <= self.last_cli_unenc:
            raise ms.ClientViolation('unencrypted msg_id %#x not valid/increasing' % mid)
        self.last_cli_unenc = mid
        return pkt[20:]

    # ---- main
    def run(self):
        srv = self.srv
        try:
            self.pending_pkt = self.recv_packet()
            if self.pending_pkt[:8] == b'\0' * 8:
                self._hs(srv.rsa)
            self.encrypted_loop()
        except ms.ClientViolation as e:
            srv.violation('dc%d: %s' % (self.dc, e))
        except TLError as e:
            srv.violation('dc%d: TL: %s' % (self.dc, e))
        except (EOFError, ConnectionError, socket.timeout, OSError):
            pass
        except Exception as e:  # bug in the fake server itself: make it visible
            import traceback
            srv.violation('SERVER BUG: %r %s' % (e, traceback.format_exc()))
        finally:
            try:
                self.sock.close()
            except OSError:
                pass

    def _hs(self, rsa):
        srv = self.srv
        r = Rd(self.recv_unenc())
        if r.u32() != ms.C_REQ_PQ_MULTI:
            raise ms.ClientViolation('first message is not req_pq_multi')
        nonce = r.raw(16)
        if r.left():
            raise ms.ClientViolation('trailing bytes after req_pq_multi')
        server_nonce = os.urandom(16)
        pp, qq = sorted((ms.small_prime(30), ms.small_prime(31)))
        pq = pp * qq
        self.send_unenc(p32(ms.C_RESPQ) + nonce + server_nonce + tl_bytes(pq.to_bytes(8, 'big')) +
                        p32(C_VECTOR) + p32(2) + p64(struct.unpack('<Q', os.urandom(8))[0]) + p64(rsa['fp']))
        r = Rd(self.recv_unenc())
        if r.u32() != ms.C_REQ_DH:
            raise ms.ClientViolation('req_DH_params expected')
        if r.raw(16) != nonce or r.raw(16) != server_nonce:
            raise ms.ClientViolation('req_DH_params: nonce mismatch')
        cp, cq, fp, enc = r.string(), r.string(), r.u64(), r.string()
        if r.left():
            raise ms.ClientViolation('trailing bytes after req_DH_params')
        if fp != rsa['fp']:
            raise ms.ClientViolation('req_DH_params: wrong fingerprint')
        if int.from_bytes(cp, 'big') != pp or int.from_bytes(cq, 'big') != qq or len(cp) != 4 or len(cq) != 4:
            raise ms.ClientViolation('req_DH_params: wrong p/q')
        if len(enc) != 256 or int.from_bytes(enc, 'big') >= rsa['n']:
            raise ms.ClientViolation('bad encrypted_data')
        kae = pow(int.from_bytes(enc, 'big'), rsa['d'], rsa['n']).to_bytes(256, 'big')
        tk = ms._xor(kae[:32], ms.sha256(kae[32:]))
        dwh = ms.ige(kae[32:], tk, b'\0' * 32, False)
        data_pad = dwh[:192][::-1]
        if ms.sha256(tk, data_pad) != dwh[192:]:
            raise ms.ClientViolation('RSA_PAD hash mismatch')
        ri = Rd(data_pad)
        if ri.u32() != ms.C_PQ_INNER_DC:
            raise ms.ClientViolation('p_q_inner_data_dc expected')
        ipq, ip, iq = ri.string(), ri.string(), ri.string()
        if ri.raw(16) != nonce or ri.raw(16) != server_nonce:
            raise ms.ClientViolation('p_q_inner_data: nonce mismatch')
        new_nonce = ri.raw(32)
        dcv = ri.i32()
        if dcv != self.dc:
            raise ms.ClientViolation('handshake dc=%d, connected to DC %d' % (dcv, self.dc))
        if (int.from_bytes(ipq, 'big'), int.from_bytes(ip, 'big'), int.from_bytes(iq, 'big')) != (pq, pp, qq):
            raise ms.ClientViolation('p_q_inner_data: pq/p/q mismatch')
        sn_nn = ms.sha1(server_nonce, new_nonce)
        tmp_key = ms.sha1(new_nonce, server_nonce) + sn_nn[:12]
        tmp_iv = sn_nn[12:20] + ms.sha1(new_nonce, new_nonce) + new_nonce[:4]
        g = [x for x in range(2, 8) if ms.g_valid_for(TG_PRIME, x)][0]
        while True:
            a = int.from_bytes(os.urandom(256), 'big') % (TG_PRIME - 2) + 1
            ga = pow(g, a, TG_PRIME)
            if (1 << 1984) <= ga <= TG_PRIME - (1 << 1984):
                break
        answer = (p32(ms.C_DH_INNER) + nonce + server_nonce + pi32(g) + tl_bytes(P_BYTES) +
                  tl_bytes(ms.int_bytes(ga)) + pi32(int(time.time())))
        awh = ms.sha1(answer) + answer
        awh += os.urandom(-len(awh) % 16)
        self.send_unenc(p32(ms.C_DH_OK) + nonce + server_nonce + tl_bytes(ms.ige(awh, tmp_key, tmp_iv, True)))
        r = Rd(self.recv_unenc())
        if r.u32() != ms.C_SET_CLIENT:
            raise ms.ClientViolation('set_client_DH_params expected')
        if r.raw(16) != nonce or r.raw(16) != server_nonce:
            raise ms.ClientViolation('set_client_DH_params: nonce mismatch')
        enc = r.string()
        if r.left() or len(enc) % 16 or len(enc) < 48:
            raise ms.ClientViolation('set_client_DH_params: bad encrypted_data')
        dec = ms.ige(enc, tmp_key, tmp_iv, False)
        hh, body = dec[:20], dec[20:]
        ri = Rd(body)
        if ri.u32() != ms.C_CLIENT_INNER or ri.raw(16) != nonce or ri.raw(16) != server_nonce:
            raise ms.ClientViolation('client_DH_inner_data mismatch')
        retry = ri.u64()
        gb_raw = ri.string()
        if ms.sha1(body[:ri.o]) != hh or retry != 0:
            raise ms.ClientViolation('client_DH_inner_data: hash/retry_id')
        gb = int.from_bytes(gb_raw, 'big')
        if not ((1 << 1984) <= gb <= TG_PRIME - (1 << 1984)):
            raise ms.ClientViolation('g_b out of the safe range')
        key = pow(gb, a, TG_PRIME).to_bytes(256, 'big')
        aux = ms.sha1(key)[:8]
        nnh = ms.sha1(new_nonce, b'\x01', aux)[4:]
        salt = struct.unpack('<q', ms._xor(new_nonce[:8], server_nonce[:8]))[0]
        rec = KeyRec(self.dc, key, salt)
        with srv_lock(self.srv):      # register BEFORE answering: the client may use the key immediately
            self.srv.keys[(self.dc, rec.key_id)] = rec
            self.srv.handshakes[self.dc] += 1
            self.srv.all_keys.append(key)
        self.send_unenc(p32(ms.C_GEN_OK) + nonce + server_nonce + nnh)
        self.key, self.fresh = rec, True

    # ---- encryption
    def _aes(self, msg_key, x):
        k = self.key.key
        a = ms.sha256(msg_key, k[x:x + 36])
        b = ms.sha256(k[40 + x:40 + x + 36], msg_key)
        return a[:8] + b[8:24] + a[24:32], b[:8] + a[8:24] + b[24:32]

    def seal(self, body, mid, seq, sess):
        head = struct.pack('<qQQiI', self.key.salt, sess, mid, seq, len(body))
        base = len(head) + len(body)
        pad = 12 + (-(base + 12)) % 16 + 16 * random.choice([0, 0, 1, 2, 5])
        plain = head + body + os.urandom(pad)
        msg_key = ms.sha256(self.key.key[96:128], plain)[8:24]
        k, iv = self._aes(msg_key, 8)
        return p64(self.key.key_id) + msg_key + ms.ige(plain, k, iv, True)

    def open(self, pkt):
        if len(pkt) < 56 or (len(pkt) - 24) % 16:
            raise ms.ClientViolation('encrypted packet of length %d' % len(pkt))
        msg_key = pkt[8:24]
        k, iv = self._aes(msg_key, 0)
        plain = ms.ige(pkt[24:], k, iv, False)
        if ms.sha256(self.key.key[88:120], plain)[8:24] != msg_key:
            raise ms.ClientViolation('msg_key mismatch')
        salt, sess, mid, seq, ln = struct.unpack('<qQQiI', plain[:32])
        pad = len(plain) - 32 - ln
        if ln % 4 or pad < 12 or pad > 1024:
            raise ms.ClientViolation('msg length %d padding %d out of rule' % (ln, pad))
        return salt, sess, mid, seq, plain[32:32 + ln]

    def next_seq(self, content):
        s = self.srv_seq * 2 + (1 if content else 0)
        if content:
            self.srv_seq += 1
        return s

    def send_enc(self, body, sess, content=True, mod=1):
        self.send_packet(self.seal(body, self.srv_msg_id(mod), self.next_seq(content), sess))

    def container_body(self, items):
        out = p32(C_CONTAINER) + p32(len(items))
        for body, content, mod in items:
            out += p64(self.srv_msg_id(mod)) + pi32(self.next_seq(content)) + p32(len(body)) + body
        return out

    # ---- encrypted loop
    def encrypted_loop(self):
        srv = self.srv
        first = True
        while True:
            pkt = self.recv_packet()
            if len(pkt) == 4:
                raise ms.ClientViolation('error packet from the client')
            kid = struct.unpack('<Q', pkt[:8])[0]
            if self.key is None or kid != self.key.key_id:
                with srv.lock:
                    rec = srv.keys.get((self.dc, kid))
                if rec is None or self.key is not None:
                    self.send_packet(pi32(TRANSPORT_ERR_404))
                    self.sock.settimeout(5)
                    try:
                        while True:
                            self.recv_packet()
                    except Exception:
                        return
                self.key, self.fresh = rec, False
            act = srv.take_fault('packet', self.dc, '*')
            if act and act[0] == 'transport':
                self.send_packet(pi32(act[1]))
                self.sock.settimeout(5)
                try:
                    while True:
                        self.recv_packet()
                except Exception:
                    return
            salt, sess, mid, seq, body = self.open(pkt)
            with srv.lock:
                keep = self.handle_top(salt, sess, mid, seq, body)
            if keep == 'drop':
                return

    def bad_msg(self, mid, seq, code, sess):
        self.send_enc(p32(C_BAD_MSG) + p64(mid) + pi32(seq) + p32(code), sess, content=False)

    def handle_top(self, salt, sess, mid, seq, body):
        srv, key = self.srv, self.key
        if salt != key.salt:
            if self.fresh:
                srv.violation('dc%d: salt %#x differs from the handshake salt' % (self.dc, salt & (2**64 - 1)))
            else:
                srv.notes.append('dc%d: stored key reused with unknown salt (%#x): answered bad_server_salt' %
                                 (self.dc, salt & (2**64 - 1)))
            self.rejected.add(mid)
            self.send_enc(p32(C_BAD_SALT) + p64(mid) + pi32(seq) + p32(48) + p64(key.salt), sess, content=False)
            return None
        self.fresh = False
        st = key.sessions.setdefault(sess, {'inited': False, 'new_sent': False, 'max_id': 0, 'last_seq': -1})
        if mid % 4:
            srv.violation('msg_id %#x not divisible by 4' % mid)
            self.bad_msg(mid, seq, 18, sess)
            return None
        now = time.time()
        if (mid >> 32) < now - 300:
            self.bad_msg(mid, seq, 16, sess)
            return None
        if (mid >> 32) > now + 30:
            self.bad_msg(mid, seq, 17, sess)
            return None
        if mid <= st['max_id'] and mid not in self.rejected:
            srv.violation('dc%d: msg_id not increasing (%#x <= %#x)' % (self.dc, mid, st['max_id']))
            self.bad_msg(mid, seq, 16, sess)
            return None
        st['max_id'] = max(st['max_id'], mid)
        ctor = struct.unpack('<I', body[:4])[0] if len(body) >= 4 else 0
        service = ctor in (C_MSGS_ACK, C_CONTAINER)
        if service and seq % 2:
            srv.violation('seq_no %d odd on a non-content message' % seq)
        if not service and seq % 2 == 0:
            srv.violation('seq_no %d even on content message %08x' % (seq, ctor))
        if seq < st['last_seq'] or (seq == st['last_seq'] and seq % 2):
            srv.violation('dc%d: seq_no %d not monotonic (previous %d)' % (self.dc, seq, st['last_seq']))
        st['last_seq'] = max(st['last_seq'], seq)

        out = []                       # (body, content, mod)
        if not st['new_sent']:
            st['new_sent'] = True
            out.append((p32(C_NEW_SESSION) + p64(mid) + os.urandom(8) + p64(key.salt & (2**64 - 1)), True, 3))
        action = self.dispatch(mid, body, out, st, sess, 0)
        if action == 'drop':
            return 'drop'
        self.flush(out, sess, mid, service)
        if srv.drop_after_init > 0 and not st.get('dropped'):
            srv.drop_after_init -= 1
            st['dropped'] = True
            time.sleep(0.05)
            return 'drop'
        return None

    def flush(self, out, sess, mid, service):
        srv = self.srv
        wrap = srv.wrap
        if 'noise' in wrap:
            sch = srv.schema
            noise = [
                sch.enc(('obj', 'Updates'), {'_': 'updatesTooLong'}),
                sch.enc(('obj', 'Updates'), {'_': 'updateShort', 'date': int(time.time()),
                                                  'update': {'_': 'updateUserStatus', 'user_id': 1234567,
                                                             'status': {'_': 'userStatusRecently'}}}),
                sch.enc(('obj', 'Updates'), {'_': 'updateShort', 'date': int(time.time()),
                                                  'update': {'_': 'updateDcOptions', 'dc_options': [
                                                      {'_': 'dcOption', 'id': 2, 'ip_address': '192.0.2.77', 'port': 1}]}}),
                sch.enc(('obj', 'Updates'), {'_': 'updates', 'updates': [{'_': 'updateConfig'}],
                                                  'users': [], 'chats': [], 'date': int(time.time()), 'seq': 0}),
            ]
            pre = [(n, True, 3) for n in noise]
            out = out[:-1] + pre + out[-1:] if out else pre
            out = out + [(noise[0], True, 3)]
        if 'container' in wrap:
            items = list(out)
            if not service:
                items.insert(0, (p32(C_MSGS_ACK) + p32(C_VECTOR) + p32(1) + p64(mid), False, 1))
            if items:
                self.send_enc(self.container_body(items), sess, content=False)
            return
        for b, c, m in out:
            if 'gzip_outer' in wrap and b[:4] == p32(C_RPC_RESULT):
                b = p32(C_GZIP) + tl_bytes(gz(b))
            self.send_enc(b, sess, content=c, mod=m)

    # ---- dispatch of one message
    def dispatch(self, mid, body, out, st, sess, depth):
        srv = self.srv
        if depth > 4 or len(body) < 4:
            raise ms.ClientViolation('bad nesting/short body')
        ctor = struct.unpack('<I', body[:4])[0]
        r = ms.Rd(body[4:])
        if ctor == C_CONTAINER:
            n = r.u32()
            for _ in range(n):
                imid, iseq, ilen = r.u64(), r.i32(), r.u32()
                ib = r.raw(ilen)
                ic = struct.unpack('<I', ib[:4])[0] if len(ib) >= 4 else 0
                if imid % 4:
                    srv.violation('container: inner msg_id not divisible by 4')
                if (ic in (C_MSGS_ACK, C_CONTAINER)) == bool(iseq % 2):
                    srv.violation('container: inner seq_no %d wrong parity for %08x' % (iseq, ic))
                if self.dispatch(imid, ib, out, st, sess, depth + 1) == 'drop':
                    return 'drop'
            if r.left():
                raise ms.ClientViolation('trailing bytes in container')
        elif ctor == C_GZIP:
            try:
                inner = zlib.decompress(r.string(), 31)
            except zlib.error:
                raise ms.ClientViolation('invalid gzip_packed')
            return self.dispatch(mid, inner, out, st, sess, depth + 1)
        elif ctor == C_MSGS_ACK:
            pass
        elif ctor in (C_PING, C_PING_DD):
            pid = r.i64()
            if ctor == C_PING_DD and r.i32() != 75:
                srv.violation('ping_delay_disconnect: disconnect_delay != 75')
            out.append((p32(C_PONG) + p64(mid) + struct.pack('<q', pid), True, 1))
        else:
            return self.call(mid, body, out, st)
        return None

    def rpc_out(self, out, mid, payload, gzip_it=False):
        if gzip_it or 'gzip' in self.srv.wrap:
            payload = p32(C_GZIP) + tl_bytes(gz(payload))
        out.append((p32(C_RPC_RESULT) + p64(mid) + payload, True, 1))

    def rpc_err(self, out, mid, code, msg):
        out.append((p32(C_RPC_RESULT) + p64(mid) + p32(C_RPC_ERROR) + pi32(code) + tl_bytes(msg.encode()), True, 1))

    def call(self, mid, body, out, st):
        srv, sch = self.srv, self.srv.schema
        try:
            req = sch.decode_call(body)
        except (TLError, ms.ClientViolation) as e:
            srv.violation('dc%d: request does not decode: %s (body %s...)' % (self.dc, e, body[:12].hex()))
            self.rpc_err(out, mid, 500, 'INTERNAL')
            return None
        # layer + initConnection wrapper
        inner, wrapped = req, False
        if inner['_'] == 'invokeWithLayer':
            if inner['layer'] != LAYER:
                srv.violation('invokeWithLayer: layer %d, expected %d' % (inner['layer'], LAYER))
            inner, wrapped = inner['query'], True
            if inner['_'] == 'initConnection':
                ic = inner
                if ic['api_id'] != srv.api_id:
                    srv.violation('initConnection: api_id %d, expected %d' % (ic['api_id'], srv.api_id))
                for f in ('device_model', 'system_version', 'app_version', 'system_lang_code', 'lang_code'):
                    if not ic[f]:
                        srv.violation('initConnection: %s is empty' % f)
                if 'proxy' in ic or 'params' in ic:
                    srv.violation('initConnection: unexpected proxy/params')
                inner = ic['query']
                st['inited'] = True
        if not st['inited']:
            srv.violation('dc%d: first call of the session is not invokeWithLayer(initConnection(...)) but %s' %
                          (self.dc, req['_']))
            self.rpc_err(out, mid, 400, 'CONNECTION_NOT_INITED')
            return None
        if inner['_'] in ('invokeWithLayer', 'initConnection') or (wrapped is False and req['_'] in ('initConnection',)):
            srv.violation('dc%d: nested/odd wrapper %s' % (self.dc, inner['_']))
            self.rpc_err(out, mid, 400, 'CONNECTION_NOT_INITED')
            return None
        method = inner['_']
        srv.calls.append((self.dc, method, inner))
        act = srv.take_fault('call', self.dc, method)
        if act:
            if act[0] == 'drop':
                return 'drop'
            if act[0] == 'rpc_error':
                self.rpc_err(out, mid, act[1], act[2])
                return None
            if act[0] == 'raw':        # replace the answer by arbitrary bytes (malformed TL)
                try:
                    res = self.run_method(method, inner)
                    default = sch.enc_result(sch.func(method).rtype, res)
                except RpcError:
                    default = b''
                self.rpc_out(out, mid, act[1](default))
                return None
        try:
            res = self.run_method(method, inner)
        except RpcError as e:
            self.rpc_err(out, mid, e.code, e.msg)
            return None
        try:
            payload = sch.enc_result(sch.func(method).rtype, res)
        except (TLError, KeyError) as e:
            srv.violation('SERVER BUG: cannot encode result of %s: %r' % (method, e))
            self.rpc_err(out, mid, 500, 'INTERNAL')
            return None
        self.rpc_out(out, mid, payload)
        return None

    # ---- API methods
    def run_method(self, method, q):
        srv, key = self.srv, self.key
        if key.revoked and method != 'help.getConfig':
            raise RpcError(401, key.revoked)
        fn = getattr(self, 'm_' + method.replace('.', '_'), None)
        if fn is None:
            srv.violation('dc%d: unexpected method %s' % (self.dc, method))
            raise RpcError(400, 'METHOD_NOT_IMPLEMENTED')
        return fn(q)

    def digits(self, s):
        d = re.sub(r'\D', '', s)
        if d != s:
            self.srv.notes.append('phone sent as %r (not digits only)' % s)
        return d

    def m_help_getConfig(self, q):
        return self.srv.config(self.dc)

    def m_auth_sendCode(self, q):
        srv = self.srv
        if srv.api_id_invalid or q['api_id'] != srv.api_id or q['api_hash'] != srv.api_hash:
            if not srv.api_id_invalid:
                srv.violation('auth.sendCode: api_id/api_hash differ from the ones given to the client')
            raise RpcError(400, 'API_ID_INVALID')
        phone = self.digits(q['phone_number'])
        if not 7 <= len(phone) <= 15:
            raise RpcError(400, 'PHONE_NUMBER_INVALID')
        acct = srv.accounts.get(phone)
        if acct is None:
            acct = srv.add_account(phone, home=srv.default_home, registered=False, first='', last='', username=None)
        if acct.home != self.dc and not srv.sendcode_any_dc:
            raise RpcError(303, 'PHONE_MIGRATE_%d' % acct.home)
        h = ''.join(srv.rnd.choice('0123456789abcdef') for _ in range(20))
        typ, nxt, timeout = srv.code_type_fn(srv, acct, 0)
        rec = CodeRec(phone, h, acct.code, self.dc, typ)
        srv.codes[h] = rec
        if typ.get('_') == 'auth.sentCodeSuccess':
            self.key.user_id = acct.uid
        return self.sent_code(h, typ, nxt, timeout)

    def sent_code(self, h, typ, nxt, timeout):
        if typ.get('_') in ('auth.sentCodeSuccess', 'auth.sentCodePaymentRequired'):
            return typ
        r = {'_': 'auth.sentCode', 'type': typ, 'phone_code_hash': h}
        if nxt:
            r['next_type'] = nxt
        if timeout is not None:
            r['timeout'] = timeout
        return r

    def m_auth_resendCode(self, q):
        srv = self.srv
        phone = self.digits(q['phone_number'])
        rec = srv.codes.get(q['phone_code_hash'])
        if rec is None or rec.phone != phone or rec.cancelled or rec.expired:
            raise RpcError(400, 'PHONE_CODE_EXPIRED')
        acct = srv.accounts[phone]
        rec.resends += 1
        r = srv.code_type_fn(srv, acct, rec.resends)
        if r is None:
            raise RpcError(400, 'SEND_CODE_UNAVAILABLE')
        typ, nxt, timeout = r
        rec.ctype = typ
        h = rec.hash
        if srv.resend_new_hash:
            rec.expired = True
            h = ''.join(srv.rnd.choice('0123456789abcdef') for _ in range(20))
            n = CodeRec(phone, h, rec.code, self.dc, typ)
            n.resends = rec.resends
            srv.codes[h] = n
        return self.sent_code(h, typ, nxt, timeout)

    def m_auth_cancelCode(self, q):
        rec = self.srv.codes.get(q['phone_code_hash'])
        if rec is None or rec.phone != self.digits(q['phone_number']):
            raise RpcError(400, 'PHONE_CODE_EXPIRED')
        rec.cancelled = True
        return True

    def m_auth_signIn(self, q):
        srv, key = self.srv, self.key
        phone = self.digits(q['phone_number'])
        rec = srv.codes.get(q['phone_code_hash'])
        if rec is None or rec.phone != phone or rec.cancelled or rec.expired:
            raise RpcError(400, 'PHONE_CODE_EXPIRED')
        acct = srv.accounts[phone]
        if rec.dc != self.dc:      # a code hash is only known by the DC that issued it
            raise RpcError(400, 'PHONE_CODE_EXPIRED')
        is_email = rec.ctype.get('_') == 'auth.sentCodeTypeEmailCode'
        code = q.get('phone_code')
        ev = q.get('email_verification')
        if code is None and ev is None:
            srv.violation('auth.signIn without phone_code and without email_verification')
            raise RpcError(400, 'PHONE_CODE_EMPTY')
        if is_email and srv.expect_email_verification:
            if ev is None or ev['_'] != 'emailVerificationCode':
                srv.violation('auth.signIn after sentCodeTypeEmailCode must carry email_verification=emailVerificationCode '
                              '(got phone_code=%s)' % ('yes' if code is not None else 'no'))
                raise RpcError(400, 'PHONE_CODE_INVALID')
            code = ev['code']
        elif ev is not None:
            srv.violation('auth.signIn: email_verification sent but the code type is %s' % rec.ctype['_'])
        if code is not None and code == '':
            raise RpcError(400, 'PHONE_CODE_EMPTY')
        if code != rec.code:
            rec.bad_tries += 1
            raise RpcError(400, 'PHONE_CODE_INVALID')
        if acct.home != self.dc:
            raise RpcError(303, 'USER_MIGRATE_%d' % acct.home)
        if not acct.registered:
            key.signup = (phone, rec.hash)
            return {'_': 'auth.authorizationSignUpRequired',
                    'terms_of_service': {'_': 'help.termsOfService', 'popup': True,
                                         'id': {'_': 'dataJSON', 'data': '{"id":"tos1"}'},
                                         'text': 'Be nice. èé', 'entities': [
                                             {'_': 'messageEntityBold', 'offset': 0, 'length': 2}], 'min_age_confirm': 18}}
        if acct.password is not None:
            key.pw_phone = phone
            raise RpcError(401, 'SESSION_PASSWORD_NEEDED')
        rec.expired = True
        key.user_id = acct.uid
        return srv.authorization(acct)

    def m_auth_signUp(self, q):
        srv, key = self.srv, self.key
        phone = self.digits(q['phone_number'])
        if key.signup is None or key.signup != (phone, q['phone_code_hash']):
            raise RpcError(400, 'PHONE_CODE_EXPIRED')
        if not q['first_name'].strip():
            raise RpcError(400, 'FIRSTNAME_INVALID')
        acct = srv.accounts[phone]
        acct.first, acct.last, acct.registered = q['first_name'], q['last_name'], True
        acct.username = None
        srv.signups = getattr(srv, 'signups', []) + [(q['first_name'], q['last_name'])]
        key.signup, key.user_id = None, acct.uid
        srv.codes[q['phone_code_hash']].expired = True
        return srv.authorization(acct)

    def m_account_getPassword(self, q):
        srv, key = self.srv, self.key
        acct = None
        if key.pw_phone:
            acct = srv.accounts[key.pw_phone]
        elif key.user_id is not None:
            acct = next(a for a in srv.accounts.values() if a.uid == key.user_id)
        else:
            srv.violation('account.getPassword before SESSION_PASSWORD_NEEDED / on an unauthorized key')
            raise RpcError(401, 'AUTH_KEY_UNREGISTERED')
        return srv.password_result(acct, key)

    def m_auth_checkPassword(self, q):
        srv, key = self.srv, self.key
        pw = q['password']
        if key.pw_phone is None:
            srv.violation('auth.checkPassword without a pending 2FA login')
            raise RpcError(401, 'AUTH_KEY_UNREGISTERED')
        acct = srv.accounts[key.pw_phone]
        if pw['_'] == 'inputCheckPasswordEmpty':
            srv.violation('auth.checkPassword with inputCheckPasswordEmpty')
            raise RpcError(400, 'PASSWORD_HASH_INVALID')
        if key.srp is None or pw['srp_id'] != key.srp[0]:
            raise RpcError(400, 'SRP_ID_INVALID')
        sid, b, B = key.srp
        key.srp = None            # one attempt per set of parameters
        srv.last_srp = pw
        ok, why = srp_check(pw['A'], pw['M1'], acct.v, b, B, acct.s1, acct.s2)
        if not ok:
            if why != 'M1 mismatch':
                srv.violation('auth.checkPassword: ' + why)
            srv.srp_failures = getattr(srv, 'srp_failures', 0) + 1
            raise RpcError(400, 'PASSWORD_HASH_INVALID')
        key.pw_phone, key.user_id = None, acct.uid
        return srv.authorization(acct)

    def m_users_getUsers(self, q):
        srv, key = self.srv, self.key
        ids = q['id']
        if len(ids) != 1 or ids[0]['_'] != 'inputUserSelf':
            srv.violation('users.getUsers: expected [inputUserSelf]')
        if key.user_id is None:
            raise RpcError(401, 'AUTH_KEY_UNREGISTERED')
        acct = next(a for a in srv.accounts.values() if a.uid == key.user_id)
        return [srv.user_dict(acct)]

    def m_auth_logOut(self, q):
        srv, key = self.srv, self.key
        if key.user_id is None:
            raise RpcError(401, 'AUTH_KEY_UNREGISTERED')
        srv.keys.pop((self.dc, key.key_id), None)
        srv.logged_out = getattr(srv, 'logged_out', 0) + 1
        return {'_': 'auth.loggedOut'}


def srv_lock(srv):
    return srv.lock


def gz(b):
    c = zlib.compressobj(9, zlib.DEFLATED, 31)
    return c.compress(b) + c.flush()


if __name__ == '__main__':
    import tempfile
    tmp = tempfile.mkdtemp()
    rsa = ms.make_rsa_key(tmp)
    s = LoginServer(rsa, 12345, 'a' * 32)
    s.add_account('393331234567', home=2)
    print('base port', s.start(), 'keyfile', rsa['keyfile'], flush=True)
    while True:
        time.sleep(1)
