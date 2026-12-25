# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Secret chats for the fake server of the chat tests, used by tests/test_e2e.py: the server side (the qts queue, the
encryption methods, updates.getDifference) and the other person's device (class Peer), an implementation of the end-to-end
protocol of its own, written from the specification (core.telegram.org/api/end-to-end, /seq_no, /pfs, /schema).
The Peer checks every byte the client sends; what is wrong goes to srv.violations."""
import hashlib
import os
import struct
import time

import chats_server as cs
import mtproto_server as ms

# the prime printed in the security guidelines
PRIME = int(
    'C71CAEB9C6B1C9048E6C522F70F13F73980D40238E3E21C14934D037563D930F48198A0AA7C14058229493D22530F4DBFA336F6E0AC925139543AE'
    'D44CCE7C3720FD51F69458705AC68CD4FE6B6B13ABDC9746512969328454F18FAF8C595F642477FE96BB2A941D5BCD1D4AC8CC49880708FA9B378E'
    '3C4F3A9060BEE67CF9A4A4A695811051907E162753B56B0F6B410DBA74D8A84B2A14B3144E0EF1284754FD17ED950D5965B4B9DD46582DB1178D16'
    '9C6BC465B0D6FF9CA3928FEF5B9AE4E418FC15E83EBEA0F87FA9FF5EED70050DED2849F47BF959D956850CE929851F0D8115F635B105EE2E4E15D0'
    '4B2454BF6F4FADF034B10403119CD8E3B92FCC5B', 16)
G = 3
LAYER = 101


def b256(n):
    return n.to_bytes(256, 'big')


def num(b):
    return int.from_bytes(b, 'big')


def fingerprint(key):
    return struct.unpack('<q', hashlib.sha1(key).digest()[-8:])[0]


def sha256(*p):
    return hashlib.sha256(b''.join(p)).digest()


def kdf(key, msg_key, x):
    a = sha256(msg_key, key[x:x + 36])
    b = sha256(key[40 + x:76 + x], msg_key)
    return a[0:8] + b[8:24] + a[24:32], b[0:8] + a[8:24] + b[24:32]


# ------------------------------------------------------------------ TL of the inner objects
def u32(x):
    return struct.pack('<I', x & 0xffffffff)


def i64(x):
    return struct.pack('<q', x)


def tlb(b):
    if len(b) < 254:
        h = bytes([len(b)])
    else:
        h = b'\xfe' + len(b).to_bytes(3, 'little')
    d = h + b
    return d + bytes(-len(d) % 4)


class Rd:
    def __init__(self, d):
        self.d, self.p = d, 0

    def take(self, n):
        assert self.p + n <= len(self.d), 'short TL'
        r = self.d[self.p:self.p + n]
        self.p += n
        return r

    def u(self):
        return struct.unpack('<I', self.take(4))[0]

    def i(self):
        return struct.unpack('<i', self.take(4))[0]

    def q(self):
        return struct.unpack('<q', self.take(8))[0]

    def b(self):
        n = self.take(1)[0]
        head = 1
        if n == 254:
            n = int.from_bytes(self.take(3), 'little')
            head = 4
        r = self.take(n)
        self.take(-(head + n) % 4)
        return r

    def left(self):
        return len(self.d) - self.p


ENT = {0xbd610bc9: 'bold', 0x826f8b60: 'italic', 0x28a20571: 'code', 0x73924be0: 'pre', 0x76a6d327: 'text_url',
       0x6ed02538: 'url', 0x64e475c2: 'email', 0xfa04579d: 'mention', 0x6f635b0d: 'hashtag', 0x9c4e7e8b: 'underline',
       0xbf0693d4: 'strike', 0x20df5d0: 'quote'}
ENT_ID = {v: k for k, v in ENT.items()}

ACT = {'ttl': 0xa1733aec, 'read': 0x0c4f40be, 'delete': 0x65614304, 'screenshot': 0x8ac1f475, 'flush': 0x6719e45c,
       'resend': 0x511110b0, 'layer': 0xf3048883, 'typing': 0xccb27641, 'request_key': 0xf3c9611b,
       'accept_key': 0x6fe1735b, 'abort_key': 0xdd05ec6b, 'commit_key': 0xec2e0b9b, 'noop': 0xa82fdd63}
ACT_NAME = {v: k for k, v in ACT.items()}


def enc_ids(ids):
    return u32(0x1cb5c415) + u32(len(ids)) + b''.join(i64(x) for x in ids)


def enc_action(a):
    kind = a[0]
    r = u32(ACT.get(kind, 0x12345678))
    if kind in ('ttl', 'layer'):
        r += u32(a[1])
    elif kind in ('read', 'delete', 'screenshot'):
        r += enc_ids(a[1])
    elif kind == 'resend':
        r += u32(a[1]) + u32(a[2])
    elif kind == 'typing':
        r += u32(0x16bf744e)
    elif kind == 'request_key':
        r += i64(a[1]) + tlb(a[2])
    elif kind == 'accept_key':
        r += i64(a[1]) + tlb(a[2]) + i64(a[3])
    elif kind == 'abort_key':
        r += i64(a[1])
    elif kind == 'commit_key':
        r += i64(a[1]) + i64(a[2])
    return r


def dec_action(r):
    k = ACT_NAME[r.u()]
    if k in ('ttl', 'layer'):
        return (k, r.i())
    if k in ('read', 'delete', 'screenshot'):
        assert r.u() == 0x1cb5c415
        return (k, [r.q() for _ in range(r.u())])
    if k == 'resend':
        return (k, r.i(), r.i())
    if k == 'request_key':
        return (k, r.q(), r.b())
    if k == 'accept_key':
        return (k, r.q(), r.b(), r.q())
    if k == 'abort_key':
        return (k, r.q())
    if k == 'commit_key':
        return (k, r.q(), r.q())
    if k == 'typing':
        r.u()
    return (k,)


def service(rid, action):
    return u32(0x73164160) + i64(rid) + enc_action(action)


def message(rid, text, ttl=0, entities=None, reply=0, media=None, ctor=0x91cc4674):
    flags = (1 << 9 if media is not None else 0) | (1 << 7 if entities else 0) | (1 << 3 if reply else 0)
    r = u32(ctor) + u32(flags) + i64(rid) + u32(ttl) + tlb(text.encode('utf-8') if isinstance(text, str) else text)
    if media is not None:
        r += media
    if entities:
        r += u32(0x1cb5c415) + u32(len(entities))
        for e in entities:
            r += u32(ENT_ID[e[0]]) + u32(e[1]) + u32(e[2])
            if e[0] in ('pre', 'text_url'):
                r += tlb(e[3].encode())
    if reply:
        r += i64(reply)
    return r


def dec_message(body):
    r = Rd(body)
    ctor = r.u()
    if ctor == 0x73164160:
        rid = r.q()
        m = {'rid': rid, 'action': dec_action(r)}
    else:
        assert ctor == 0x91cc4674, 'unexpected constructor %08x' % ctor
        flags = r.u()
        m = {'rid': r.q(), 'ttl': r.i(), 'text': r.b().decode('utf-8'), 'entities': [], 'reply': 0}
        assert flags & ~((1 << 9) | (1 << 7) | (1 << 3)) == 0, 'flags %x' % flags
        if flags & (1 << 7):
            assert r.u() == 0x1cb5c415
            for _ in range(r.u()):
                kind = ENT[r.u()]
                e = (kind, r.i(), r.i())
                if kind in ('pre', 'text_url'):
                    e += (r.b().decode(),)
                m['entities'].append(e)
        if flags & (1 << 3):
            m['reply'] = r.q()
    assert r.left() == 0, 'trailing bytes'
    return m


# ------------------------------------------------------------------ the other device
class Peer:
    def __init__(self, hub, cid, originator):
        self.hub, self.cid, self.originator = hub, cid, originator
        self.key = None
        self.keys = {}                  # fingerprint -> key
        self.in_next = self.out_next = 0
        self.log = {}                   # own out_seq -> (in_seq, body)
        self.queue = {}                 # out_seq -> message
        self.asked = False
        self.got = []                   # messages of the client, in order
        self.wire = []                  # (rid, data) as received
        self.layer = LAYER
        self.client_layer = 0
        self.auto_rekey = True
        self.rk = None                  # ('requested', id, a) | ('accepted', id, key)
        self.broken = []
        self.serve_resend = True

    def violate(self, what):
        self.hub.srv.violation('secret chat %d: %s' % (self.cid, what))

    def set_key(self, key):
        self.key = key
        self.fp = fingerprint(key)
        self.keys[self.fp] = key

    # -- sending
    def seal(self, body, out_seq, in_seq, key=None, layer=None, pad=None, x=None, parity=(None, None), mutate=None):
        key = key or self.key
        x = (0 if self.originator else 8) if x is None else x
        in_p = 0 if self.originator else 1
        out_p = 1 - in_p
        wire_in = 2 * in_seq + (in_p if parity[0] is None else parity[0])
        wire_out = 2 * out_seq + (out_p if parity[1] is None else parity[1])
        w = u32(0x1be31789) + tlb(os.urandom(15)) + u32(self.layer if layer is None else layer) + u32(wire_in) + u32(wire_out) + body
        plain = u32(len(w)) + w
        if pad is None:
            pad = 12 + (-(len(plain) + 12)) % 16 + 16 * (os.urandom(1)[0] % 4)
        plain += os.urandom(pad)
        if mutate:
            plain = mutate(plain)
        mk = sha256(key[88 + x:120 + x], plain)[8:24]
        aes, iv = kdf(key, mk, x)
        return struct.pack('<q', fingerprint(key)) + mk + ms.ige(plain, aes, iv, True)

    def make(self, body, **kw):
        """A new message: takes the next sequence number. Returns the encrypted bytes."""
        seq = self.out_next
        self.out_next += 1
        self.log[seq] = (self.in_next, body)
        return self.seal(body, seq, self.in_next, **kw)

    def again(self, seq, **kw):
        in_seq, body = self.log[seq]
        return self.seal(body, seq, in_seq, **kw)

    def act(self, *action, **kw):
        data = self.make(service(rid(), action))
        if kw.get('deliver', True):
            self.hub.deliver(self.cid, data, service_msg=True)
        return data

    def say(self, text, deliver=True, seal=None, **kw):
        r = kw.pop('rid', None) or rid()
        data = self.make(message(r, text, **kw), **(seal or {}))
        self.last_rid = r
        if deliver:
            self.hub.deliver(self.cid, data)
        return data

    def notify_layer(self):
        self.act('layer', self.layer)

    # -- receiving
    def receive(self, outer_rid, data):
        self.wire.append((outer_rid, data))
        fp = struct.unpack('<q', data[:8])[0]
        x = 8 if self.originator else 0
        key = self.keys.get(fp)
        early = False
        if key is None and self.rk and self.rk[0] == 'accepted' and fingerprint(self.rk[2]) == fp:
            key, early = self.rk[2], True
        if key is None:
            return self.violate('unknown key fingerprint')
        mk = data[8:24]
        if (len(data) - 24) % 16:
            return self.violate('length')
        aes, iv = kdf(key, mk, x)
        plain = ms.ige(data[24:], aes, iv, False)
        if sha256(key[88 + x:120 + x], plain)[8:24] != mk:
            return self.violate('msg_key')
        n = struct.unpack('<I', plain[:4])[0]
        pad = len(plain) - 4 - n
        if n % 4 or not 12 <= pad <= 1024:
            return self.violate('inner length %d padding %d' % (n, pad))
        r = Rd(plain[4:4 + n])
        if r.u() != 0x1be31789:
            return self.violate('no layer wrapper')
        if len(r.b()) < 15:
            return self.violate('random_bytes')
        layer, wire_in, wire_out = r.i(), r.i(), r.i()
        if layer not in (73, 101):                  # 73 until the client has heard our layer
            self.violate('layer %d' % layer)
        in_p = 1 if self.originator else 0          # the client's parities
        if wire_in & 1 != in_p or wire_out & 1 != 1 - in_p:
            return self.violate('parity in %d out %d' % (wire_in, wire_out))
        in_seq, out_seq = wire_in >> 1, wire_out >> 1
        if in_seq > self.out_next:
            self.violate('in_seq beyond what was sent')
        if early:
            self.switch(self.rk[2])
        body = r.d[r.p:]
        try:
            m = dec_message(body)
        except (AssertionError, KeyError) as e:
            return self.violate('bad inner object: %s' % e)
        if m['rid'] != outer_rid:
            self.violate('random_id of the request and of the message differ')
        m.update(seq=out_seq, in_seq=in_seq, fp=fp, body=body)
        if out_seq < self.in_next or out_seq in self.queue:
            return
        a = m.get('action')
        if a and a[0] == 'resend' and self.serve_resend:
            self.resend(a[1], a[2])
        self.queue[out_seq] = m
        if out_seq > self.in_next and not self.asked:
            self.asked = True
            p = 1 - in_p                             # parity of the client's out_seq_no
            self.act('resend', 2 * self.in_next + p, 2 * (out_seq - 1) + p)
        while self.in_next in self.queue:
            m = self.queue.pop(self.in_next)
            self.in_next += 1
            self.handle(m)
        if not self.queue:
            self.asked = False

    def resend(self, start, end):
        p = 1 if self.originator else 0              # parity of this side's out_seq_no
        if start & 1 != p or end & 1 != p:
            return self.violate('resend parity %d %d (mine %d)' % (start, end, p))
        for seq in range(start >> 1, (end >> 1) + 1):
            if seq not in self.log:
                return self.violate('resend of %d never sent' % seq)
            self.hub.deliver(self.cid, self.again(seq))

    def switch(self, key):
        self.set_key(key)
        self.rk = None

    def handle(self, m):
        self.got.append(m)
        a = m.get('action')
        if not a:
            return
        if a[0] == 'layer':
            self.client_layer = a[1]
        elif a[0] == 'request_key' and self.auto_rekey:
            if self.rk and self.rk[0] == 'requested':
                if self.rk[1] > a[1]:
                    return
                self.rk = None
            b = num(os.urandom(256))
            key = b256(pow(num(a[2]), b, PRIME))
            self.rk = ('accepted', a[1], key)
            self.act('accept_key', a[1], b256(pow(G, b, PRIME)), fingerprint(key))
        elif a[0] == 'accept_key' and self.auto_rekey:
            if not self.rk or self.rk[0] != 'requested' or self.rk[1] != a[1]:
                return self.violate('accept_key for an exchange not running')
            key = b256(pow(num(a[2]), self.rk[2], PRIME))
            if fingerprint(key) != a[3]:
                return self.violate('accept_key fingerprint')
            self.act('commit_key', a[1], fingerprint(key))
            self.switch(key)
        elif a[0] == 'commit_key' and self.auto_rekey:
            if self.rk and self.rk[0] == 'accepted':
                if self.rk[1] != a[1] or fingerprint(self.rk[2]) != a[2]:
                    return self.violate('commit_key mismatch')
                self.switch(self.rk[2])
                self.act('noop')

    def start_rekey(self, exchange_id=None, deliver=True):
        a = num(os.urandom(256))
        ex = exchange_id if exchange_id is not None else rid()
        self.rk = ('requested', ex, a)
        return self.act('request_key', ex, b256(pow(G, a, PRIME)), deliver=deliver)

    def texts(self):
        return [m['text'] for m in self.got if 'text' in m]

    def actions(self, kind):
        return [m['action'] for m in self.got if m.get('action') and m['action'][0] == kind]


def rid():
    return struct.unpack('<q', os.urandom(8))[0] or 1


# ------------------------------------------------------------------ the server
class Hub:
    def __init__(self, srv):
        self.srv = srv
        self.chats = {}                 # id -> dict
        self.peers = {}                 # id -> Peer
        self.qts = 100
        self.queue = []                 # (qts, EncryptedMessage)
        self.pending_updates = []       # updateEncryption made while nobody listened
        self.acked = []                 # receivedQueue
        self.diff_calls = []
        self.calls = []                 # (method, details)
        self.offline = False            # nothing is pushed
        self.hold = False               # what the client sends does not reach the peer
        self.slice_size = 0
        self.too_long = 0
        self.fail_send = []             # (code, message, deliver_first)
        self.next_id = 7000
        self.me = 0
        self.bad_prime = False

    # -- pushing
    def push(self, upd):
        if not self.offline and self.srv.live:
            self.srv.push_updates({'_': 'updateShort', 'update': upd, 'date': int(time.time())})
            return True
        return False

    def encryption(self, chat):
        upd = {'_': 'updateEncryption', 'chat': chat, 'date': int(time.time())}
        if not self.push(upd):
            self.pending_updates.append(upd)

    def deliver(self, cid, data, service_msg=False, push=True, qts=None):
        """Puts an encrypted message in the client's queue and pushes it."""
        self.qts += 1
        m = {'_': 'encryptedMessageService' if service_msg else 'encryptedMessage', 'random_id': rid(), 'chat_id': cid,
             'date': int(time.time()), 'bytes': data}
        if not service_msg:
            m['file'] = {'_': 'encryptedFileEmpty'}
        self.queue.append((self.qts, m))
        if push:
            self.push({'_': 'updateNewEncryptedMessage', 'message': m, 'qts': self.qts})

    # -- what the other person does
    def peer_requests(self, uid, a=None, g_a=None):
        cid = self.next_id
        self.next_id += 1
        a = a or num(os.urandom(256))
        g_a = g_a if g_a is not None else b256(pow(G, a, PRIME))
        c = {'id': cid, 'access_hash': rid(), 'admin': uid, 'me': self.me, 'a': a, 'g_a': g_a,
             'state': 'requested'}
        self.chats[cid] = c
        self.peers[cid] = Peer(self, cid, True)
        self.encryption({'_': 'encryptedChatRequested', 'id': cid, 'access_hash': c['access_hash'], 'date': int(time.time()),
                         'admin_id': uid, 'participant_id': c['me'], 'g_a': g_a})
        return cid

    def peer_accepts(self, cid, fp=None, g_b=None, notify=True):
        c, p = self.chats[cid], self.peers[cid]
        b = num(os.urandom(256))
        key = b256(pow(num(c['g_a']), b, PRIME))
        p.set_key(key)
        c['state'] = 'ok'
        self.encryption({'_': 'encryptedChat', 'id': cid, 'access_hash': c['access_hash'], 'date': int(time.time()),
                         'admin_id': c['admin'], 'participant_id': c['peer'],
                         'g_a_or_b': g_b if g_b is not None else b256(pow(G, b, PRIME)),
                         'key_fingerprint': fp if fp is not None else fingerprint(key)})
        if notify:
            p.notify_layer()

    def peer_discards(self, cid, history=False):
        self.chats[cid]['state'] = 'discarded'
        d = {'_': 'encryptedChatDiscarded', 'id': cid}
        if history:
            d['history_deleted'] = True
        self.encryption(d)


def input_chat(conn, q):
    hub = conn.srv.hub
    p = q['peer']
    c = hub.chats.get(p['chat_id'])
    if p['_'] != 'inputEncryptedChat' or not c or c['access_hash'] != p['access_hash']:
        conn.srv.violation('bad inputEncryptedChat')
        raise cs.RpcError(400, 'CHAT_ID_INVALID')
    return c


def m_getDhConfig(self, q):
    self.srv.hub.calls.append(('getDhConfig', q['random_length']))
    return {'_': 'messages.dhConfig', 'g': G, 'p': b256(PRIME - 2 if self.srv.hub.bad_prime else PRIME), 'version': 3, 'random': os.urandom(q['random_length'])}


def m_requestEncryption(self, q):
    hub = self.srv.hub
    u = q['user_id']
    rec = self.srv.users.get(u.get('user_id'))
    if u['_'] != 'inputUser' or not rec or rec['access_hash'] != u['access_hash']:
        self.srv.violation('requestEncryption: bad InputUser')
    g = num(q['g_a'])
    if not (len(q['g_a']) == 256 and 2 ** 1984 <= g <= PRIME - 2 ** 1984):
        self.srv.violation('requestEncryption: g_a out of range')
    cid = hub.next_id
    hub.next_id += 1
    c = {'id': cid, 'access_hash': rid(), 'admin': self.key.user_id, 'me': self.key.user_id, 'peer': u['user_id'],
         'g_a': q['g_a'], 'state': 'waiting'}
    hub.chats[cid] = c
    hub.peers[cid] = Peer(hub, cid, False)
    hub.calls.append(('request', cid))
    return {'_': 'encryptedChatWaiting', 'id': cid, 'access_hash': c['access_hash'], 'date': int(time.time()),
            'admin_id': c['admin'], 'participant_id': u['user_id']}


def m_acceptEncryption(self, q):
    hub = self.srv.hub
    c = input_chat(self, q)
    p = hub.peers[c['id']]
    hub.calls.append(('accept', c['id']))
    if c['state'] == 'discarded':
        raise cs.RpcError(400, 'ENCRYPTION_ALREADY_DECLINED')
    if c['state'] == 'ok':
        raise cs.RpcError(400, 'ENCRYPTION_ALREADY_ACCEPTED')
    g_b = num(q['g_b'])
    if not (len(q['g_b']) == 256 and 2 ** 1984 <= g_b <= PRIME - 2 ** 1984):
        self.srv.violation('acceptEncryption: g_b out of range')
    key = b256(pow(g_b, c['a'], PRIME))
    if fingerprint(key) != q['key_fingerprint']:
        self.srv.violation('acceptEncryption: wrong fingerprint')
    p.set_key(key)
    c['state'] = 'ok'
    p.notify_layer()
    if hub.fail_send and hub.fail_send[0][1] == 'ACCEPT':
        code = hub.fail_send.pop(0)[0]
        raise cs.RpcError(code, 'INTERNAL')
    return {'_': 'encryptedChat', 'id': c['id'], 'access_hash': c['access_hash'], 'date': int(time.time()),
            'admin_id': c['admin'], 'participant_id': c['me'], 'g_a_or_b': c['g_a'], 'key_fingerprint': q['key_fingerprint']}


def m_discardEncryption(self, q):
    hub = self.srv.hub
    hub.calls.append(('discard', q['chat_id'], bool(q.get('delete_history'))))
    c = hub.chats.get(q['chat_id'])
    if not c:
        raise cs.RpcError(400, 'CHAT_ID_EMPTY')
    if c['state'] == 'discarded':
        raise cs.RpcError(400, 'ENCRYPTION_ALREADY_DECLINED')
    c['state'] = 'discarded'
    return True


def send(self, q, service_msg):
    hub = self.srv.hub
    c = input_chat(self, q)
    hub.calls.append(('sendService' if service_msg else 'send', c['id'], q['random_id'], q['data']))
    if c['state'] == 'discarded':
        raise cs.RpcError(400, 'ENCRYPTION_DECLINED')
    fail = hub.fail_send.pop(0) if hub.fail_send and hub.fail_send[0][1] != 'ACCEPT' else None
    if (not fail or fail[2]) and not hub.hold:
        hub.peers[c['id']].receive(q['random_id'], q['data'])
    if fail:
        raise cs.RpcError(fail[0], fail[1])
    return {'_': 'messages.sentEncryptedMessage', 'date': int(time.time())}


def m_sendEncrypted(self, q):
    return send(self, q, False)


def m_sendEncryptedService(self, q):
    return send(self, q, True)


def m_receivedQueue(self, q):
    hub = self.srv.hub
    if q['max_qts'] > hub.qts:
        self.srv.violation('receivedQueue beyond qts')
    hub.acked.append(q['max_qts'])
    return []


def m_readEncryptedHistory(self, q):
    c = input_chat(self, q)
    self.srv.hub.calls.append(('read', c['id'], q['max_date']))
    return True


def m_getDifference(self, q):
    hub = self.srv.hub
    hub.diff_calls.append((q['qts'], q['date'], q['pts']))
    if q['qts'] > hub.qts:
        self.srv.violation('getDifference with a qts never issued')
    if hub.too_long:
        hub.too_long -= 1
        return {'_': 'updates.differenceTooLong', 'pts': self.srv.pts}
    msgs = [(n, m) for n, m in hub.queue if n > q['qts']]
    state = self.srv.state_obj()
    sliced = hub.slice_size and len(msgs) > hub.slice_size
    if sliced:
        msgs = msgs[:hub.slice_size]
        state['qts'] = msgs[-1][0]
    ups, hub.pending_updates = hub.pending_updates, []
    if not msgs and not ups:
        return {'_': 'updates.differenceEmpty', 'date': state['date'], 'seq': state['seq']}
    r = {'_': 'updates.differenceSlice' if sliced else 'updates.difference', 'new_messages': [],
         'new_encrypted_messages': [m for _, m in msgs], 'other_updates': ups, 'chats': [], 'users': []}
    r['intermediate_state' if sliced else 'state'] = state
    return r


def install():
    base_state, base_init = cs.ChatsServer.state_obj, cs.ChatsServer.__init__

    def init(self, *a, **kw):
        base_init(self, *a, **kw)
        self.hub = Hub(self)

    def state_obj(self):
        s = base_state(self)
        s['qts'] = self.hub.qts
        return s

    cs.ChatsServer.__init__ = init
    cs.ChatsServer.state_obj = state_obj
    for name, fn in (('getDhConfig', m_getDhConfig), ('requestEncryption', m_requestEncryption),
                     ('acceptEncryption', m_acceptEncryption), ('discardEncryption', m_discardEncryption),
                     ('sendEncrypted', m_sendEncrypted), ('sendEncryptedService', m_sendEncryptedService),
                     ('receivedQueue', m_receivedQueue), ('readEncryptedHistory', m_readEncryptedHistory)):
        setattr(cs.ChatConn, 'm_messages_' + name, fn)
    cs.ChatConn.m_updates_getDifference = m_getDifference
