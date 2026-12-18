#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Fake MTProto 2.0 server for the tests of the C client (core/).

Written from the spec (core.telegram.org/mtproto/{auth_key,description,service_messages}),
WITHOUT looking at core/*.c: the point is to find its bugs. Standard library + libcrypto only,
through ctypes (AES-ECB only; IGE, RSA_PAD and DH are written here) + the `openssl` CLI for the keys.

The server strictly checks the client and records every violation in
`server.violations`; `server.stage` says how far the handshake got.
The mutations (`mutation=`) make the server behave in a hostile way.
"""
import ctypes
import hashlib
import os
import random
import socket
import struct
import subprocess
import threading
import time
import zlib

LIBCRYPTO = '/usr/lib/x86_64-linux-gnu/libcrypto.so.3'

# ---------------------------------------------------------------- costruttori
C_REQ_PQ_MULTI = 0xbe7e8ef1
C_RESPQ = 0x05162463
C_REQ_DH = 0xd712e4be
C_DH_OK = 0xd0e8075c
C_DH_INNER = 0xb5890dba
C_SET_CLIENT = 0xf5045f1f
C_CLIENT_INNER = 0x6643b654
C_GEN_OK = 0x3bcbf734
C_GEN_RETRY = 0x46dc1fb9
C_GEN_FAIL = 0xa69dae02
C_PQ_INNER_DC = 0xa9f55f95
C_CONTAINER = 0x73f1f8dc
C_RPC_RESULT = 0xf35c6d01
C_GZIP = 0x3072cfa1
C_MSGS_ACK = 0x62d6b459
C_NEW_SESSION = 0x9ec20908
C_BAD_SALT = 0xedab447b
C_BAD_MSG = 0xa7eff811
C_RPC_ERROR = 0x2144ca19
C_PING_DD = 0xf3427b8c
C_PING = 0x7abe77ec
C_PONG = 0x347773c5
C_GETCONFIG = 0xc4f9186b
C_INVOKE_LAYER = 0xda9b0d0d
C_INIT_CONN = 0xc1cd5ea9
C_CONFIG = 0xcc1a241e
C_DCOPTION = 0x18b7a10d
C_VECTOR = 0x1cb5c415
C_BOOL_TRUE = 0x997275b5
C_BOOL_FALSE = 0xbc799737


class ClientViolation(Exception):
    pass


# ---------------------------------------------------------------- AES via ctypes
_lc = ctypes.CDLL(LIBCRYPTO)
_lc.EVP_CIPHER_CTX_new.restype = ctypes.c_void_p
_lc.EVP_aes_256_ecb.restype = ctypes.c_void_p
_lc.EVP_CIPHER_CTX_free.argtypes = [ctypes.c_void_p]
_lc.EVP_CipherInit_ex.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_char_p, ctypes.c_char_p, ctypes.c_int]
_lc.EVP_CIPHER_CTX_set_padding.argtypes = [ctypes.c_void_p, ctypes.c_int]
_lc.EVP_CipherUpdate.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.POINTER(ctypes.c_int),
                                 ctypes.c_char_p, ctypes.c_int]


class _Ecb:
    def __init__(self, key, enc):
        assert len(key) == 32
        self.ctx = _lc.EVP_CIPHER_CTX_new()
        if _lc.EVP_CipherInit_ex(self.ctx, _lc.EVP_aes_256_ecb(), None, key, None, 1 if enc else 0) != 1:
            raise RuntimeError('EVP_CipherInit_ex')
        _lc.EVP_CIPHER_CTX_set_padding(self.ctx, 0)
        self.out = ctypes.create_string_buffer(32)
        self.outl = ctypes.c_int(0)

    def block(self, b):
        if _lc.EVP_CipherUpdate(self.ctx, self.out, ctypes.byref(self.outl), b, 16) != 1:
            raise RuntimeError('EVP_CipherUpdate')
        return self.out.raw[:16]

    def close(self):
        _lc.EVP_CIPHER_CTX_free(self.ctx)


def _xor(a, b):
    return bytes(x ^ y for x, y in zip(a, b))


def ige(data, key, iv, enc):
    """AES-256-IGE. iv = y0(16) || x0(16): y_i = E(x_i ^ y_{i-1}) ^ x_{i-1}."""
    assert len(data) % 16 == 0 and len(iv) == 32
    ecb = _Ecb(key, enc)
    try:
        y_prev, x_prev = iv[:16], iv[16:]
        out = []
        for i in range(0, len(data), 16):
            blk = data[i:i + 16]
            if enc:
                y = _xor(ecb.block(_xor(blk, y_prev)), x_prev)
                x_prev, y_prev = blk, y
                out.append(y)
            else:
                x = _xor(ecb.block(_xor(blk, x_prev)), y_prev)
                y_prev, x_prev = blk, x
                out.append(x)
        return b''.join(out)
    finally:
        ecb.close()


def sha1(*p):
    return hashlib.sha1(b''.join(p)).digest()


def sha256(*p):
    return hashlib.sha256(b''.join(p)).digest()


# ---------------------------------------------------------------- TL
def p32(x):
    return struct.pack('<I', x & 0xffffffff)


def pi32(x):
    return struct.pack('<i', x)


def p64(x):
    return struct.pack('<Q', x & 0xffffffffffffffff)


def tl_bytes(b):
    n = len(b)
    if n < 254:
        h = bytes([n])
    else:
        h = b'\xfe' + n.to_bytes(3, 'little')
    s = h + b
    return s + b'\0' * (-len(s) % 4)


def int_bytes(x):
    return x.to_bytes(max(1, (x.bit_length() + 7) // 8), 'big')


class Rd:
    def __init__(self, d):
        self.d, self.o = d, 0

    def left(self):
        return len(self.d) - self.o

    def raw(self, n):
        if n < 0 or self.o + n > len(self.d):
            raise ClientViolation('TL: read past the end')
        r = self.d[self.o:self.o + n]
        self.o += n
        return r

    def u32(self):
        return struct.unpack('<I', self.raw(4))[0]

    def i32(self):
        return struct.unpack('<i', self.raw(4))[0]

    def u64(self):
        return struct.unpack('<Q', self.raw(8))[0]

    def i64(self):
        return struct.unpack('<q', self.raw(8))[0]

    def string(self):
        b = self.raw(1)[0]
        if b < 254:
            n, hdr = b, 1
        elif b == 254:
            n, hdr = int.from_bytes(self.raw(3), 'little'), 4
        else:
            raise ClientViolation('TL: string length prefix 0xff')
        s = self.raw(n)
        self.raw(-(hdr + n) % 4)
        return s


# ---------------------------------------------------------------- numeri
def is_prime(n, rounds=24):
    if n < 2:
        return False
    for sp in (2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37):
        if n % sp == 0:
            return n == sp
    d, s = n - 1, 0
    while d % 2 == 0:
        d //= 2
        s += 1
    rnd = random.SystemRandom()
    for _ in range(rounds):
        a = rnd.randrange(2, n - 1)
        x = pow(a, d, n)
        if x in (1, n - 1):
            continue
        for _ in range(s - 1):
            x = x * x % n
            if x == n - 1:
                break
        else:
            return False
    return True


def small_prime(bits):
    rnd = random.SystemRandom()
    while True:
        c = rnd.getrandbits(bits) | (1 << (bits - 1)) | 1
        if is_prime(c):
            return c


def rsa_fingerprint(n, e):
    d = sha1(tl_bytes(int_bytes(n)), tl_bytes(int_bytes(e)))
    return struct.unpack('<Q', d[-8:])[0]


def _openssl(*args, inp=None):
    return subprocess.run(['openssl'] + list(args), input=inp, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, timeout=60, check=True).stdout.decode()


def make_rsa_key(tmpdir):
    """Test RSA 2048 key. Returns a dict n,e,d,fp,keyfile (probe format)."""
    pem = os.path.join(tmpdir, 'rsa.pem')
    subprocess.run(['openssl', 'genrsa', '-out', pem, '2048'], stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL, timeout=60, check=True)
    txt = _openssl('rsa', '-in', pem, '-noout', '-text')
    fields, cur = {}, None
    for line in txt.splitlines():
        if line and not line[0].isspace():
            cur = line.split(':')[0]
            fields[cur] = line.split(':', 1)[1].strip()
        elif cur:
            fields[cur] += line.strip().replace(':', '')
    n = int(fields['modulus'].replace(':', ''), 16)
    d = int(fields['privateExponent'].replace(':', ''), 16)
    e = int(fields['publicExponent'].split()[0])
    assert n.bit_length() == 2048
    kf = os.path.join(tmpdir, 'key.txt')
    with open(kf, 'w') as f:
        f.write('%0512x\n%d\n' % (n, e))
    return {'n': n, 'e': e, 'd': d, 'fp': rsa_fingerprint(n, e), 'keyfile': kf}


def modp14(tmpdir, group='modp_2048'):
    """2048-bit safe prime from a named OpenSSL group: modp_2048 = MODP group 14 (RFC 3526),
    ffdhe2048 = RFC 7919 (here g=7 is not a quadratic residue)."""
    pem = os.path.join(tmpdir, 'dh_%s.pem' % group)
    subprocess.run(['openssl', 'genpkey', '-genparam', '-algorithm', 'DH', '-pkeyopt', 'group:' + group,
                    '-out', pem], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=60, check=True)
    for line in _openssl('asn1parse', '-in', pem).splitlines():
        if 'INTEGER' in line and ':' in line:
            v = line.rsplit(':', 1)[1].strip()
            p = int(v, 16)
            break
    assert p.bit_length() == 2048 and p % 8 == 7
    return p


def g_valid_for(p, g):
    """Telegram rule: g generates the subgroup of order (p-1)/2 (quadratic residue)."""
    if g == 2:
        ok = p % 8 == 7
    elif g == 3:
        ok = p % 3 == 2
    elif g == 4:
        ok = True
    elif g == 5:
        ok = p % 5 in (1, 4)
    elif g == 6:
        ok = p % 24 in (19, 23)
    elif g == 7:
        ok = p % 7 in (3, 5, 6)
    else:
        return False
    # cross-check with Euler's criterion (p is a safe prime)
    assert ok == (pow(g, (p - 1) // 2, p) == 1), 'inconsistent g table'
    return ok


def gen_unsafe_prime():
    """2048-bit prime with composite (p-1)/2."""
    while True:
        p = int(_openssl('prime', '-generate', '-bits', '2048').strip())
        if p.bit_length() == 2048 and not is_prime((p - 1) // 2):
            return p


def gen_composite_like(p):
    c = p + 2
    while is_prime(c) or c.bit_length() != 2048:
        c += 2
    return c


# ---------------------------------------------------------------- server
STAGES = ['connect', 'pq', 'req_dh', 'set_client', 'authkey', 'encrypted']


class MtprotoServer:
    def __init__(self, rsa, prime, g, dc=2, mutation=None, clock_offset=0, retries=0, bad_salt=False,
                 container=False, gzip=None, test_mode=False, recv_timeout=60, unsafe_prime=None, non_qr_g=None):
        self.rsa, self.p, self.g, self.dc = rsa, prime, g, dc
        self.mutation = mutation
        self.clock_offset = clock_offset
        self.retries = retries
        self.bad_salt = bad_salt
        self.container = container
        self.gzip = container if gzip is None else gzip
        self.test_mode = test_mode
        self.recv_timeout = recv_timeout
        self.unsafe_prime = unsafe_prime
        self.non_qr_g = non_qr_g
        self.served = set()
        self.violations = []
        self.events = []
        self.notes = []
        self.stage = 'connect'
        self.key_id = None
        self.config_date = None
        self.n_dcs = 5
        self.bad_msg_sent = 0
        self.lsock = None
        self.port = None
        self.conns = []
        self._stop = False
        self._lock = threading.Lock()

    # -- gestione ciclo di vita
    def start(self):
        self.lsock = socket.socket()
        self.lsock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.lsock.bind(('127.0.0.1', 0))
        self.lsock.listen(4)
        self.port = self.lsock.getsockname()[1]
        threading.Thread(target=self._accept, daemon=True).start()
        return self.port

    def stop(self):
        self._stop = True
        try:
            self.lsock.close()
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

    def _accept(self):
        while not self._stop:
            try:
                s, _ = self.lsock.accept()
            except OSError:
                return
            s.settimeout(self.recv_timeout)
            self.conns.append(s)
            threading.Thread(target=self._serve, args=(s,), daemon=True).start()

    def violation(self, msg):
        with self._lock:
            self.violations.append(msg)

    def _advance(self, stage):
        if STAGES.index(stage) > STAGES.index(self.stage):
            self.stage = stage

    def now(self):
        return time.time() + self.clock_offset

    # -- trasporto abridged
    def _recv_exact(self, n):
        buf = b''
        while len(buf) < n:
            c = self.sock.recv(n - len(buf))
            if not c:
                raise EOFError
            buf += c
        return buf

    def _recv_packet(self):
        if not self._got_hdr:
            if self._recv_exact(1) != b'\xef':
                raise ClientViolation('abridged: primo byte != 0xef')
            self._got_hdr = True
        b = self._recv_exact(1)[0]
        if b >= 0x7f:
            if b != 0x7f:
                raise ClientViolation('abridged: length prefix %#x' % b)
            words = int.from_bytes(self._recv_exact(3), 'little')
            if words < 0x7f:
                raise ClientViolation('abridged: length %d encoded in the long form' % words)
        else:
            words = b
        if words == 0 or words > (1 << 22):
            raise ClientViolation('abridged: absurd length of %d words' % words)
        return self._recv_exact(words * 4)

    def _send_packet(self, data):
        assert len(data) % 4 == 0
        w = len(data) // 4
        hdr = bytes([w]) if w < 0x7f else b'\x7f' + w.to_bytes(3, 'little')
        self.sock.sendall(hdr + data)

    # -- server msg_id
    def _srv_msg_id(self, mod=1):
        t = self.now()
        mid = (int(t) << 32) | (int((t - int(t)) * (1 << 30)) << 2)
        mid = (mid & ~3) | mod
        if mid <= self._last_srv_id:
            mid = (self._last_srv_id + 4) & ~3 | mod
            if mid <= self._last_srv_id:
                mid += 4
        self._last_srv_id = mid
        return mid

    def _send_unenc(self, data):
        mid = self._srv_msg_id(1)
        self._send_packet(p64(0) + p64(mid) + p32(len(data)) + data)

    def _recv_unenc(self):
        pkt = self._recv_packet()
        if len(pkt) == 4:
            raise ClientViolation('4-byte packet from the client')
        if len(pkt) < 20:
            raise ClientViolation('unencrypted packet too short')
        if pkt[:8] != b'\0' * 8:
            raise ClientViolation('auth_key_id != 0 during the handshake')
        mid = struct.unpack('<Q', pkt[8:16])[0]
        ln = struct.unpack('<I', pkt[16:20])[0]
        if ln != len(pkt) - 20 or ln % 4:
            raise ClientViolation('message_data_length %d inconsistent with the packet (%d)' % (ln, len(pkt) - 20))
        if mid % 4 != 0:
            raise ClientViolation('msg_id not divisible by 4 (%#x)' % mid)
        if mid <= self._last_cli_unenc:
            raise ClientViolation('msg_id not increasing')
        self._last_cli_unenc = mid
        return pkt[20:]

    # -- connection
    def _serve(self, sock):
        self.sock = sock
        self._got_hdr = False
        self._last_srv_id = 0
        self._last_cli_unenc = 0
        try:
            self._advance('connect')
            self._handshake()
            self._encrypted_loop()
        except ClientViolation as e:
            self.violation(str(e))
            self.events.append('violation')
        except (EOFError, ConnectionError, socket.timeout, OSError):
            self.events.append('closed')
        finally:
            try:
                sock.close()
            except OSError:
                pass

    # ------------------------------------------------------------ handshake
    def _handshake(self):
        m = self.mutation
        # 1. req_pq_multi
        r = Rd(self._recv_unenc())
        if r.u32() != C_REQ_PQ_MULTI:
            raise ClientViolation('first message is not req_pq_multi')
        nonce = r.raw(16)
        if r.left():
            raise ClientViolation('extra bytes after req_pq_multi')
        if m == 'transport_404':
            self._send_packet(pi32(-404))
            while True:
                self._recv_packet()   # waits for the client to close
        server_nonce = os.urandom(16)
        pp, qq = sorted((small_prime(30), small_prime(31)))
        pq = pp * qq
        fps = [self.rsa['fp']]
        junk = struct.unpack('<Q', os.urandom(8))[0]
        if m == 'unknown_fp':
            fps = [junk]
        else:
            fps = [junk, self.rsa['fp']]
        out_nonce = os.urandom(16) if m == 'res_pq_nonce' else nonce
        self._send_unenc(p32(C_RESPQ) + out_nonce + server_nonce + tl_bytes(pq.to_bytes(8, 'big')) +
                         p32(C_VECTOR) + p32(len(fps)) + b''.join(p64(f) for f in fps))
        self._advance('pq')

        # 2. req_DH_params
        r = Rd(self._recv_unenc())
        if r.u32() != C_REQ_DH:
            raise ClientViolation('expected req_DH_params')
        if r.raw(16) != nonce:
            raise ClientViolation('req_DH_params: wrong nonce')
        if r.raw(16) != server_nonce:
            raise ClientViolation('req_DH_params: wrong server_nonce')
        cp, cq = r.string(), r.string()
        fp = r.u64()
        enc = r.string()
        if r.left():
            raise ClientViolation('extra bytes after req_DH_params')
        self._advance('req_dh')
        if fp != self.rsa['fp']:
            raise ClientViolation('req_DH_params: fingerprint %#x is not ours' % fp)
        if int.from_bytes(cp, 'big') != pp or int.from_bytes(cq, 'big') != qq or len(cp) != 4 or len(cq) != 4:
            raise ClientViolation('req_DH_params: wrong p/q (%s, %s), expected %d,%d' % (cp.hex(), cq.hex(), pp, qq))
        if len(enc) != 256:
            raise ClientViolation('encrypted_data of %d bytes' % len(enc))
        c = int.from_bytes(enc, 'big')
        if c >= self.rsa['n']:
            raise ClientViolation('RSA: input >= n')
        kae = pow(c, self.rsa['d'], self.rsa['n']).to_bytes(256, 'big')
        tk_xor, aes_enc = kae[:32], kae[32:]
        temp_key = _xor(tk_xor, sha256(aes_enc))
        dwh = ige(aes_enc, temp_key, b'\0' * 32, False)
        rev, h = dwh[:192], dwh[192:]
        data_pad = rev[::-1]
        if sha256(temp_key, data_pad) != h:
            raise ClientViolation('RSA_PAD: SHA256 hash does not match')
        ri = Rd(data_pad)
        if ri.u32() != C_PQ_INNER_DC:
            raise ClientViolation('p_q_inner_data: wrong constructor (expected p_q_inner_data_dc a9f55f95)')
        ipq, ip, iq = ri.string(), ri.string(), ri.string()
        if ri.raw(16) != nonce or ri.raw(16) != server_nonce:
            raise ClientViolation('p_q_inner_data: wrong nonce/server_nonce')
        new_nonce = ri.raw(32)
        dcv = ri.i32()
        expect_dc = (10000 + self.dc) if self.test_mode else self.dc
        if dcv != expect_dc:
            raise ClientViolation('p_q_inner_data: dc=%d, expected %d' % (dcv, expect_dc))
        if int.from_bytes(ipq, 'big') != pq or int.from_bytes(ip, 'big') != pp or int.from_bytes(iq, 'big') != qq:
            raise ClientViolation('p_q_inner_data: pq/p/q do not match')
        if len(ipq) != 8 or len(ip) != 4 or len(iq) != 4:
            raise ClientViolation('p_q_inner_data: abnormal pq/p/q lengths')

        # DH answer
        sn_nn = sha1(server_nonce, new_nonce)
        tmp_key = sha1(new_nonce, server_nonce) + sn_nn[:12]
        tmp_iv = sn_nn[12:20] + sha1(new_nonce, new_nonce) + new_nonce[:4]
        p, g = self.p, self.g
        gs = g
        prime_out = self.p
        if m == 'prime_composite':
            prime_out = gen_composite_like(self.p)
        elif m == 'prime_unsafe':
            prime_out = self.unsafe_prime
        if m == 'g_range1':
            gs = 1
        elif m == 'g_range8':
            gs = 8
        elif m == 'g_not_qr':
            gs = self.non_qr_g
        gen_p = prime_out if m in ('prime_composite', 'prime_unsafe') else p
        while True:
            a = int.from_bytes(os.urandom(256), 'big') % (gen_p - 2) + 1
            ga = pow(g if m != 'g_not_qr' else gs, a, gen_p)
            if (1 << 1984) <= ga <= gen_p - (1 << 1984):
                break
        if m == 'ga_1':
            ga = 1
        elif m == 'ga_pm1':
            ga = gen_p - 1
        elif m == 'ga_small':
            ga = 1 << 1000
        elif m == 'ga_big':
            ga = gen_p - (1 << 1000)
        elif m == 'ga_ge_p':
            ga = gen_p + 5
        inner_nonce = os.urandom(16) if m == 'inner_nonce' else nonce
        inner_sn = os.urandom(16) if m == 'inner_server_nonce' else server_nonce
        answer = (p32(C_DH_INNER) + inner_nonce + inner_sn + pi32(gs) + tl_bytes(gen_p.to_bytes(256, 'big')) +
                  tl_bytes(int_bytes(ga)) + pi32(int(self.now())))
        ah = bytearray(sha1(answer))
        if m == 'answer_hash':
            ah[3] ^= 0x40
        awh = bytes(ah) + answer
        awh += os.urandom(-len(awh) % 16)
        enc_answer = ige(awh, tmp_key, tmp_iv, True)
        out_nonce = os.urandom(16) if m == 'dhp_nonce' else nonce
        out_sn = os.urandom(16) if m == 'dhp_server_nonce' else server_nonce
        self._send_unenc(p32(C_DH_OK) + out_nonce + out_sn + tl_bytes(enc_answer))

        # 3. set_client_DH_params (with possible retries)
        retry_id_expected = 0
        attempt = 0
        while True:
            r = Rd(self._recv_unenc())
            if r.u32() != C_SET_CLIENT:
                raise ClientViolation('expected set_client_DH_params')
            if r.raw(16) != nonce or r.raw(16) != server_nonce:
                raise ClientViolation('set_client_DH_params: wrong nonce/server_nonce')
            enc = r.string()
            if r.left():
                raise ClientViolation('extra bytes after set_client_DH_params')
            self._advance('set_client')
            if len(enc) % 16 or len(enc) < 48:
                raise ClientViolation('client encrypted_data of %d bytes (not a multiple of 16)' % len(enc))
            dec = ige(enc, tmp_key, tmp_iv, False)
            hh, body = dec[:20], dec[20:]
            ri = Rd(body)
            if ri.u32() != C_CLIENT_INNER:
                raise ClientViolation('client_DH_inner_data: wrong constructor')
            if ri.raw(16) != nonce or ri.raw(16) != server_nonce:
                raise ClientViolation('client_DH_inner_data: wrong nonce/server_nonce')
            retry_id = ri.u64()
            gb_raw = ri.string()
            used = ri.o
            if sha1(body[:used]) != hh:
                raise ClientViolation('client_DH_inner_data: wrong SHA1')
            if retry_id != retry_id_expected:
                raise ClientViolation('client_DH_inner_data: retry_id %#x, expected %#x (attempt %d)' %
                                      (retry_id, retry_id_expected, attempt))
            gb = int.from_bytes(gb_raw, 'big')
            if len(gb_raw) > 256 or gb <= 1 or gb >= gen_p - 1:
                raise ClientViolation('g_b out of range')
            if not ((1 << 1984) <= gb <= gen_p - (1 << 1984)):
                raise ClientViolation('g_b outside the safety range 2^1984..p-2^1984')
            key = pow(gb, a, gen_p).to_bytes(256, 'big')
            aux = sha1(key)[:8]
            kind = b'\x01'
            if attempt < self.retries:
                kind = b'\x02'
            if m == 'dhgen_fail':
                kind = b'\x03'
            nnh = bytearray(sha1(new_nonce, kind, aux)[4:])
            if m == 'nnh' or (m == 'nnh_retry' and kind == b'\x02'):
                nnh[5] ^= 1
            on = os.urandom(16) if m == 'dhgen_nonce' else nonce
            osn = os.urandom(16) if m == 'dhgen_server_nonce' else server_nonce
            ctor = {b'\x01': C_GEN_OK, b'\x02': C_GEN_RETRY, b'\x03': C_GEN_FAIL}[kind]
            self._send_unenc(p32(ctor) + on + osn + bytes(nnh))
            if kind == b'\x01':
                break
            if kind == b'\x03':
                while True:
                    self._recv_packet()
            retry_id_expected = struct.unpack('<Q', aux)[0]
            attempt += 1
        # auth_key pronta
        self.auth_key = key
        self.key_id = struct.unpack('<Q', sha1(key)[-8:])[0]
        self.session_id = None
        self.salt = struct.unpack('<q', _xor(new_nonce[:8], server_nonce[:8]))[0]
        self.expected_salt = self.salt
        if self.bad_salt:
            self.expected_salt = struct.unpack('<q', os.urandom(8))[0]
        self._advance('authkey')
        self.attempts = attempt + 1

    # ------------------------------------------------------------ cifratura MTProto 2.0
    def _aes(self, msg_key, x):
        k = self.auth_key
        a = sha256(msg_key, k[x:x + 36])
        b = sha256(k[40 + x:40 + x + 36], msg_key)
        return a[:8] + b[8:24] + a[24:32], b[:8] + a[8:24] + b[24:32]

    def _seal(self, body, msg_id, seq, session=None):
        m = self.mutation or ''
        sess = self.session_id if session is None else session
        if m == 'enc_session':
            sess ^= 1
        head = struct.pack('<qQQiI', self.salt, sess, msg_id, seq, len(body))
        base = len(head) + len(body)
        rnd = random.Random()
        if m == 'enc_pad_long':
            pad = 1025 + (-(base + 1025)) % 16
        else:
            pad = 12 + (-(base + 12)) % 16 + 16 * rnd.choice([0, 0, 1, 2, 5, 40, 62])
            while base + pad > 1024 + base:
                pad -= 16
        plain = head + body + os.urandom(pad)
        assert len(plain) % 16 == 0
        mk_src = plain if m != 'enc_msgkey_nopad' else head + body
        msg_key = sha256(self.auth_key[88 + 8:88 + 8 + 32], mk_src)[8:24]
        key, iv = self._aes(msg_key, 8)
        ct = bytearray(ige(plain, key, iv, True))
        if m == 'enc_ciphertext':
            ct[len(ct) // 2] ^= 0x10
        mk = bytearray(msg_key)
        if m == 'enc_msg_key':
            mk[0] ^= 0x01
        kid = self.key_id ^ (1 << 20) if m == 'enc_key_id' else self.key_id
        return p64(kid) + bytes(mk) + bytes(ct)

    def _send_enc(self, body, content=True, mod=1):
        mid = self._srv_msg_id(mod)
        seq = self._next_seq(content)
        self._send_packet(self._seal(body, mid, seq))
        return mid

    def _next_seq(self, content):
        s = self._srv_seq * 2 + (1 if content else 0)
        if content:
            self._srv_seq += 1
        return s

    def _container_body(self, items):
        """items: list of (body, content). Returns the msg_container body."""
        out = p32(C_CONTAINER) + p32(len(items))
        for body, content in items:
            mid = self._srv_msg_id(1)
            out += p64(mid) + pi32(self._next_seq(content)) + p32(len(body)) + body
        return out

    def _open(self, pkt):
        if len(pkt) < 8 + 16 + 32 or (len(pkt) - 24) % 16:
            raise ClientViolation('encrypted packet of invalid length %d' % len(pkt))
        if struct.unpack('<Q', pkt[:8])[0] != self.key_id:
            raise ClientViolation('unknown auth_key_id')
        msg_key = pkt[8:24]
        key, iv = self._aes(msg_key, 0)
        plain = ige(pkt[24:], key, iv, False)
        if sha256(self.auth_key[88:88 + 32], plain)[8:24] != msg_key:
            raise ClientViolation('client msg_key not verified (computed over all the plaintext incl. padding)')
        salt, sess, mid, seq, ln = struct.unpack('<qQQiI', plain[:32])
        pad = len(plain) - 32 - ln
        if ln % 4 or pad < 12 or pad > 1024:
            raise ClientViolation('length msg=%d padding=%d breaks the rule (12..1024, len%%4==0)' % (ln, pad))
        return salt, sess, mid, seq, plain[32:32 + ln]

    def _encrypted_loop(self):
        self._srv_seq = 0
        self.max_cli_id = 0
        self.last_seq = -1
        self.rejected_ids = set()
        self.new_session_sent = False
        self.seen_msgs = 0
        self.first_pkt = True
        while True:
            pkt = self._recv_packet()
            if len(pkt) == 4:
                raise ClientViolation('error packet from the client')
            self._advance('encrypted')
            salt, sess, mid, seq, body = self._open(pkt)
            self.seen_msgs += 1
            if self.session_id is None:
                self.session_id = sess
            elif sess != self.session_id:
                raise ClientViolation('session_id changed')
            self._handle_top(salt, mid, seq, body)

    def _bad_msg(self, mid, seq, code):
        self.bad_msg_sent += 1
        self._send_enc(p32(C_BAD_MSG) + p64(mid) + pi32(seq) + p32(code), content=False, mod=1)

    def _handle_top(self, salt, mid, seq, body):
        # salt
        if salt != self.expected_salt:
            if not self.bad_salt:
                self.violation('client salt %#x differs from the agreed one' % (salt & 0xffffffffffffffff))
            self.rejected_ids.add(mid)
            new = self.expected_salt
            if self.bad_salt and self.expected_salt != self.salt:
                self.salt = new     # from now on the server speaks with the new salt
            self._send_enc(p32(C_BAD_SALT) + p64(mid) + pi32(seq) + p32(48) + p64(new), content=False, mod=1)
            self.events.append('bad_server_salt')
            return
        if self.bad_salt:
            self.salt = self.expected_salt
        # msg_id
        if mid % 4:
            self.violation('msg_id %#x not divisible by 4' % mid)
            self._bad_msg(mid, seq, 18)
            return
        t = mid >> 32
        now = self.now()
        if t < now - 300:
            self.events.append('msg_id_too_low')
            self._bad_msg(mid, seq, 16)
            return
        if t > now + 30:
            self.events.append('msg_id_too_high')
            self._bad_msg(mid, seq, 17)
            return
        if mid <= self.max_cli_id and mid not in self.rejected_ids:
            self.violation('msg_id not increasing (%#x <= %#x)' % (mid, self.max_cli_id))
            self._bad_msg(mid, seq, 16)
            return
        self.max_cli_id = max(self.max_cli_id, mid)
        # seq_no
        is_service = len(body) >= 4 and struct.unpack('<I', body[:4])[0] in (C_MSGS_ACK, C_CONTAINER)
        if is_service and seq % 2:
            self.violation('seq_no %d odd on a non-content message (ack/container) msg_id=%#x' % (seq, mid))
        if not is_service and seq % 2 == 0:
            self.violation('seq_no %d even on a content-related message %s (msg_id=%#x, packet #%d)' % (
                seq, body[:4][::-1].hex(), mid, self.seen_msgs))
        if seq < self.last_seq or (seq == self.last_seq and seq % 2):
            self.violation('seq_no %d not monotonic (previous %d)' % (seq, self.last_seq))
        self.last_seq = max(self.last_seq, seq)

        pre = []
        if not self.new_session_sent:
            self.new_session_sent = True
            pre.append((p32(C_NEW_SESSION) + p64(mid) + os.urandom(8) + p64(self.salt & 0xffffffffffffffff), True))
        resp = []
        self._dispatch(mid, body, resp)
        if self.container:
            items = list(pre)
            if not is_service:
                items.append((p32(C_MSGS_ACK) + p32(C_VECTOR) + p32(1) + p64(mid), False))
            items += resp
            if items:
                self._send_enc(self._container_body(items), content=False, mod=1)
        else:
            for b, c in pre + resp:
                self._send_enc(b, content=c, mod=3 if b[:4] == p32(C_NEW_SESSION) else 1)

    # ------------------------------------------------------------ message dispatch
    def _dispatch(self, mid, body, resp, depth=0):
        if depth > 4:
            raise ClientViolation('excessive nesting')
        if len(body) < 4:
            raise ClientViolation('body too short')
        ctor = struct.unpack('<I', body[:4])[0]
        r = Rd(body[4:])
        if ctor == C_CONTAINER:
            n = r.u32()
            for _ in range(n):
                imid, iseq, ilen = r.u64(), r.i32(), r.u32()
                ib = r.raw(ilen)
                if imid % 4:
                    self.violation('inner msg_id of the container not divisible by 4')
                self._dispatch(imid, ib, resp, depth + 1)
            if r.left():
                raise ClientViolation('extra bytes in the container')
        elif ctor == C_GZIP:
            try:
                inner = zlib.decompress(r.string(), 31)
            except zlib.error:
                raise ClientViolation('invalid gzip_packed')
            self._dispatch(mid, inner, resp, depth + 1)
        elif ctor == C_MSGS_ACK:
            pass
        elif ctor in (C_PING_DD, C_PING):
            pid = r.i64()
            if ctor == C_PING_DD:
                delay = r.i32()
                if delay != 75:
                    self.violation('ping_delay_disconnect: disconnect_delay=%d, expected 75' % delay)
            self.served.add('ping')
            resp.append((p32(C_PONG) + p64(mid) + struct.pack('<q', pid), True))
        elif ctor in (C_INVOKE_LAYER, C_INIT_CONN, C_GETCONFIG):
            res = self._rpc(mid, body, depth)
            resp.append(res)
        else:
            self.violation('unexpected constructor from the client: %08x' % ctor)

    def _rpc(self, mid, body, depth):
        ctor = struct.unpack('<I', body[:4])[0]
        r = Rd(body[4:])
        if ctor == C_INVOKE_LAYER:
            layer = r.i32()
            if not (1 <= layer <= 400):
                self.violation('invokeWithLayer: implausible layer=%d' % layer)
            inner = body[8:]
            if struct.unpack('<I', inner[:4])[0] != C_INIT_CONN:
                self.notes.append('invokeWithLayer without initConnection')
            return self._rpc(mid, inner, depth + 1)
        if ctor == C_INIT_CONN:
            flags = r.u32()
            api_id = r.i32()
            for nm in ('device_model', 'system_version', 'app_version', 'system_lang_code', 'lang_pack', 'lang_code'):
                s = r.string()
                if nm in ('device_model', 'system_version', 'app_version') and not s:
                    self.violation('initConnection: %s empty' % nm)
            if flags & 1:
                raise ClientViolation('initConnection: proxy not supported by the fake server')
            if flags & 2:
                raise ClientViolation('initConnection: params not supported by the fake server')
            if api_id <= 0:
                self.violation('initConnection: api_id=%d' % api_id)
            inner = body[r.o + 4:]
            if inner[:4] != p32(C_GETCONFIG):
                self.violation('initConnection wraps a query other than help.getConfig')
            return self._rpc(mid, inner, depth + 1)
        if ctor == C_GETCONFIG:
            if r.left():
                self.violation('extra bytes after help.getConfig')
            self.served.add('config')
            cfg = self._config()
            if self.gzip:
                cfg = p32(C_GZIP) + tl_bytes(self._gzip(cfg))
            return (p32(C_RPC_RESULT) + p64(mid) + cfg, True)
        raise ClientViolation('unexpected rpc')

    @staticmethod
    def _gzip(b):
        c = zlib.compressobj(9, zlib.DEFLATED, 31)
        return c.compress(b) + c.flush()

    def _config(self):
        if self.config_date is None:
            self.config_date = int(self.now())
        flags = (1 << 0) | (1 << 2) | (1 << 3) | (1 << 7) | (1 << 9) | (1 << 10) | (1 << 11) | (1 << 12)
        w = p32(C_CONFIG) + p32(flags)
        w += pi32(self.config_date) + pi32(self.config_date + 3600)
        w += p32(C_BOOL_TRUE if self.test_mode else C_BOOL_FALSE)
        w += pi32(self.dc)
        w += p32(C_VECTOR) + p32(self.n_dcs)
        for i in range(1, self.n_dcs + 1):
            w += p32(C_DCOPTION) + p32(0) + pi32(i) + tl_bytes(('192.0.2.%d' % i).encode()) + pi32(443)
        w += tl_bytes(b'tms.example.invalid')
        # chat_size_max megagroup_size_max forwarded_count_max online_update_period_ms offline_blur_timeout_ms
        # offline_idle_timeout_ms online_cloud_timeout_ms notify_cloud_delay_ms notify_default_delay_ms
        # push_chat_period_ms push_chat_limit edit_time_limit revoke_time_limit revoke_pm_time_limit
        # rating_e_decay stickers_recent_limit channels_read_media_period   (17 interi)
        for v in (200, 200000, 100, 120000, 5000, 30000, 300000, 30000, 1500, 60000, 2,
                  172800, 2147483647, 2147483647, 2419200, 200, 604800):
            w += pi32(v)
        w += pi32(100)                 # tmp_sessions (flags.0)
        for v in (20000, 90000, 30000, 10000):   # call_*_timeout_ms
            w += pi32(v)
        w += tl_bytes(b'https://t.example.invalid/')            # me_url_prefix
        w += tl_bytes(b'https://u.example.invalid/')            # autoupdate_url_prefix (flags.7)
        w += tl_bytes(b'gif')                                   # gif_search_username (flags.9)
        w += tl_bytes(b'foursquare')                            # venue_search_username (flags.10)
        w += tl_bytes(b'bing')                                  # img_search_username (flags.11)
        w += tl_bytes(b'')                                      # static_maps_provider (flags.12)
        w += pi32(1024) + pi32(4096) + pi32(4)                  # caption_length_max message_length_max webfile_dc_id
        w += tl_bytes(b'it') + pi32(1) + pi32(1)                # suggested_lang_code, lang_pack_version, base_ (flags.2)
        return w


# ---------------------------------------------------------------- manual use
def main():
    import argparse
    import tempfile
    ap = argparse.ArgumentParser()
    ap.add_argument('--mutation')
    ap.add_argument('--clock', type=int, default=0)
    a = ap.parse_args()
    tmp = tempfile.mkdtemp()
    rsa = make_rsa_key(tmp)
    p = modp14(tmp)
    g = [x for x in range(2, 8) if g_valid_for(p, x)][0]
    s = MtprotoServer(rsa, p, g, mutation=a.mutation, clock_offset=a.clock, unsafe_prime=gen_unsafe_prime(),
                      non_qr_g=next((x for x in range(2, 8) if not g_valid_for(p, x)), 3))
    print('port', s.start(), 'keyfile', rsa['keyfile'], flush=True)
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        pass


if __name__ == '__main__':
    main()
