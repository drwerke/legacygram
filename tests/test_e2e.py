#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Secret chats end to end: core/tgl_e2e.c with tgl_chats_e2e.inc through `build/tgl_login repl`, against the fake server
(tests/chats_server.py + tests/e2e_server.py) whose other device is an implementation of its own.
Usage: python3 tests/test_e2e.py [-v] [-k substring]."""
import os
import shutil
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_chats as tc  # noqa: E402
import e2e_server as es  # noqa: E402

tc.SCENARIOS[:] = []
scenario = tc.scenario
es.install()

ANN, BOB = 5000, 5001
WAITING, REQUESTED, ACCEPTING, READY, ENDED = 1, 2, 3, 4, 5
END_PEER, END_US, END_SERVER, END_FP, END_DH, END_PARITY, END_GAP, END_IN_SEQ, END_RESEND, END_OLD = range(1, 11)


def kv(line):
    head = line.split('\t')[0]
    d = dict(x.split('=', 1) for x in head.split()[1:] if '=' in x)
    for part in line.split('\t')[1:]:
        k, v = part.split('=', 1)
        d[k] = v
    return d


def server(t):
    srv = t.server()
    srv.hub.me = t.acct.uid
    srv.add_user(ANN, 'Ann', 'A', 'ann')
    srv.add_user(BOB, 'Bob', 'B', 'bob')
    for u in (ANN, BOB):
        srv.add_message(('user', u), 'hello', push=False)
    return srv


def on(c):
    r = c.cmd('e on')
    c.t.eq((r.kv('EON ')['rc'], r.kv('EON ')['status']), ('0', '2'), 'enabled')
    sync(c)


def client(t, srv=None):
    srv = srv or server(t)
    c = t.start(srv)
    on(c)
    return srv, c


def sync(c, poll=True):
    """Takes the updates that arrived, then does the owed work until there is none."""
    if poll:
        c.cmd('poll 250')
    for _ in range(8):
        r = c.cmd('sync')
        c.t.eq(r.rc('SYNC'), 0, 'sync')
        if not int(c.cmd('e list').kv('E2E ')['needs']):
            break
        c.cmd('poll 50')


def chats(c):
    return [kv(l) for l in c.cmd('e list').lines if l.startswith('CHAT ')]


def chat(c, cid):
    for d in chats(c):
        if int(d['id']) == cid:
            return d
    return None


def msgs(c, cid):
    return [kv(l) for l in c.cmd('e msgs %d' % cid).lines if l.startswith('EMSG ')]


def texts(c, cid, out=None):
    return [m['text'] for m in msgs(c, cid) if m['kind'] == '0' and (out is None or int(m['out']) == out)]


def stats(c):
    return {k: int(v) for k, v in kv(c.cmd('e stats').first('ESTATS ')).items()}


def events(c):
    return [kv(l) for l in c.cmd('events').lines if l.startswith('EVENT ')]


def send(c, cid, text, do_sync=True):
    r = c.cmd('e send %d %s' % (cid, text)).kv('ESEND ')
    c.t.eq(r['rc'], '0', 'send %s' % text)
    if do_sync:
        sync(c, poll=False)
    return int(r['rid'])


def incoming(t, c, srv):
    """The peer asks, the user accepts."""
    cid = srv.hub.peer_requests(ANN)
    sync(c)
    t.eq(c.cmd('e accept %d' % cid).kv('EACCEPT ')['rc'], '0', 'accept')
    sync(c)
    return cid, srv.hub.peers[cid]


def outgoing(t, c, srv, **kw):
    r = c.cmd('e request %d' % BOB).kv('EREQUEST ')
    t.eq(r['rc'], '0', 'request')
    cid = int(r['id'])
    srv.hub.peer_accepts(cid, **kw)
    sync(c)
    return cid, srv.hub.peers[cid]


def sends(srv):
    return [x for x in srv.hub.calls if x[0] in ('send', 'sendService')]


# ------------------------------------------------------------------ creation
@scenario('incoming_request_waits_for_the_user')
def sc_incoming(t):
    srv, c = client(t)
    cid = srv.hub.peer_requests(ANN)
    sync(c)
    d = chat(c, cid)
    t.eq((d['state'], d['peer'], d['orig']), (str(REQUESTED), str(ANN), '0'), 'asked, not answered')
    for _ in range(3):
        sync(c)
    t.eq([x for x in srv.hub.calls if x[0] == 'accept'], [], 'nothing accepted by itself')
    t.eq(c.cmd('e send %d x' % cid).kv('ESEND ')['rc'] != '0', True, 'no send before accepting')
    t.eq(c.cmd('e accept %d' % cid).kv('EACCEPT ')['rc'], '0', 'accept')
    sync(c)
    p = srv.hub.peers[cid]
    d = chat(c, cid)
    t.eq((d['state'], d['layer']), (str(READY), '101'), 'ready, peer layer known')
    t.eq((p.client_layer, len(p.actions('layer'))), (101, 1), 'our layer announced once')
    t.eq(int(d['keyfp'], 16), p.fp & 0xffffffffffffffff, 'same key')
    t.check(d['vis'] != '0' * 72, 'visualisation data')


@scenario('outgoing_request_text_both_ways')
def sc_outgoing(t):
    srv, c = client(t)
    r = c.cmd('e request %d' % BOB).kv('EREQUEST ')
    cid = int(r['id'])
    sync(c)
    t.eq(chat(c, cid)['state'], str(WAITING), 'waiting')
    srv.hub.peer_accepts(cid)
    sync(c)
    p = srv.hub.peers[cid]
    t.eq((chat(c, cid)['state'], chat(c, cid)['orig']), (str(READY), '1'), 'ready as originator')
    c.cmd('events')
    p.say('first from Bob')
    p.say('second **not a marker**', entities=[('bold', 0, 6), ('pre', 7, 3, 'c'), ('text_url', 0, 3, 'https://example.org')])
    sync(c)
    t.eq(texts(c, cid, 0), ['first from Bob', 'second **not a marker**'], 'received')
    t.eq(len(msgs(c, cid)[1]['fmt'].split(',')), 3, 'three entities kept')
    ev = events(c)
    t.eq([(e['secret'], e['count'], e['text'], e['sender'], e['title'], e['peer']) for e in ev], [('1', '2', '', '', '', 'none:0')],
         'the event says only that there is something')
    rid = send(c, cid, 'hello **bold** __it__ `code` caffè 🙂')
    m = p.got[-1]
    t.eq((m['text'], m['rid']), ('hello bold it code caffè 🙂', rid), 'the peer got it')
    t.eq(sorted(e[0] for e in m['entities']), ['bold', 'code', 'italic'], 'markers became entities')
    r = c.cmd('e reply %d %d an answer' % (cid, p.last_rid)).kv('ESEND ')
    sync(c, poll=False)
    t.eq((p.got[-1]['text'], p.got[-1]['reply']), ('an answer', p.last_rid), 'reply_to_random_id')
    p.say('re', reply=rid)
    sync(c)
    t.eq(int(msgs(c, cid)[-1]['reply']), rid, 'incoming reply')
    seqs = [m['seq'] for m in p.got]
    t.eq(seqs, list(range(len(seqs))), 'the client numbers its messages one by one')
    t.eq(msgs(c, cid)[2]['sent'], '1', 'marked sent')
    t.check(srv.hub.acked and srv.hub.acked[-1] == srv.hub.qts, 'queue acknowledged up to the last message')


@scenario('refuse_discard_and_accepted_elsewhere')
def sc_refuse(t):
    srv, c = client(t)
    a = srv.hub.peer_requests(ANN)
    b = srv.hub.peer_requests(BOB)
    sync(c)
    t.eq(len(chats(c)), 2, 'two requests')
    t.eq(c.cmd('e discard %d' % a).kv('EDISCARD ')['rc'], '0', 'refuse')
    sync(c, poll=False)
    t.eq([x for x in srv.hub.calls if x[0] == 'discard'], [('discard', a, False)], 'server told')
    srv.hub.encryption({'_': 'encryptedChatDiscarded', 'id': b})      # accepted on another device
    sync(c)
    t.eq(chats(c), [], 'quietly gone')
    cid, p = incoming(t, c, srv)
    send(c, cid, 'x')
    t.eq(c.cmd('e discard %d history' % cid).kv('EDISCARD ')['rc'], '0', 'end a live chat')
    sync(c, poll=False)
    t.eq([x for x in srv.hub.calls if x[0] == 'discard'][-1], ('discard', cid, True), 'with delete_history')
    t.eq(chats(c), [], 'removed')
    t.eq((stats(c)['ended'], stats(c)['endrefused']), (2, 0), 'the server confirmed both')
    cid, p = outgoing(t, c, srv)                                      # and one that we started
    send(c, cid, 'x')
    c.cmd('e discard %d' % cid)
    sync(c, poll=False)
    t.eq([x for x in srv.hub.calls if x[0] == 'discard'][-1], ('discard', cid, False), 'our own chat: the same request')
    t.eq((stats(c)['ended'], stats(c)['endrefused'], chats(c)), (3, 0, []), 'confirmed too')
    cid, p = outgoing(t, c, srv)
    srv.hub.chats[cid]['state'] = 'discarded'                         # ended there, and we were not told
    c.cmd('e discard %d' % cid)
    sync(c, poll=False)
    t.eq((stats(c)['ended'], stats(c)['endalready'], chats(c)), (3, 1, []), 'already ended')


@scenario('peer_discards_and_server_declines')
def sc_declined(t):
    srv, c = client(t)
    cid, p = incoming(t, c, srv)
    p.say('kept')
    sync(c)
    srv.hub.peer_discards(cid)
    sync(c)
    d = chat(c, cid)
    t.eq((d['state'], d['end'], d['keyfp']), (str(ENDED), str(END_PEER), '0' * 16), 'ended, key wiped')
    t.eq(texts(c, cid), ['kept'], 'history stays')
    t.eq(c.cmd('e send %d x' % cid).kv('ESEND ')['rc'] != '0', True, 'no more sending')
    cid2, p2 = incoming(t, c, srv)
    srv.hub.chats[cid2]['state'] = 'discarded'            # ENCRYPTION_DECLINED at the next send
    send(c, cid2, 'lost')
    d = chat(c, cid2)
    t.eq((d['state'], d['end']), (str(ENDED), str(END_SERVER)), 'the error ends the chat')
    cid3, p3 = incoming(t, c, srv)
    p3.say('gone soon')
    sync(c)
    srv.hub.peer_discards(cid3, history=True)
    sync(c)
    t.eq(msgs(c, cid3), [], 'history deleted when asked')


@scenario('wrong_fingerprint_and_bad_dh')
def sc_fp(t):
    srv, c = client(t)
    r = c.cmd('e request %d' % BOB).kv('EREQUEST ')
    cid = int(r['id'])
    srv.hub.peer_accepts(cid, fp=12345, notify=False)
    sync(c)
    d = chat(c, cid)
    t.eq((d['state'], d['end']), (str(ENDED), str(END_FP)), 'fingerprint mismatch discards')
    t.check(('discard', cid, False) in srv.hub.calls, 'discardEncryption sent')
    r = c.cmd('e request %d' % ANN).kv('EREQUEST ')
    cid = int(r['id'])
    srv.hub.peer_accepts(cid, g_b=es.b256(es.PRIME - 1), notify=False)
    sync(c)
    t.eq(chat(c, cid)['end'], str(END_DH), 'bad g_b')
    for bad in (es.b256(1), es.b256(2 ** 100), es.b256(es.PRIME - 2)):
        cid = srv.hub.peer_requests(ANN, g_a=bad)
        sync(c)
        t.check(c.cmd('e accept %d' % cid).kv('EACCEPT ')['rc'] != '0', 'bad g_a refused')
        sync(c, poll=False)
        t.eq(chat(c, cid)['end'], str(END_DH), 'bad g_a ends it')
    t.eq([x for x in srv.hub.calls if x[0] == 'accept'], [], 'acceptEncryption never sent')


@scenario('accept_lost_answer_is_repeated')
def sc_accept_retry(t):
    srv, c = client(t)
    cid = srv.hub.peer_requests(ANN)
    sync(c)
    srv.hub.fail_send.append((500, 'ACCEPT', True))
    c.cmd('e accept %d' % cid)
    sync(c)
    t.eq(chat(c, cid)['state'], str(ACCEPTING), 'not confirmed yet')
    t.eq(c.cmd('e list').kv('E2E ')['needs'], '0', 'waits before trying again')
    c.close()
    c = t.attach()
    c.cmd('sync')
    on(c)
    d = chat(c, cid)
    t.eq(d['state'], str(READY), 'ALREADY_ACCEPTED after our own try means done')
    t.eq(len([x for x in srv.hub.calls if x[0] == 'accept']), 2, 'two calls')


@scenario('dh_config_fresh_and_checked')
def sc_dh(t):
    srv, c = client(t)

    def configs():
        return len([x for x in srv.hub.calls if x[0] == 'getDhConfig'])

    srv.hub.bad_prime = True
    t.check(c.cmd('e request %d' % BOB).kv('EREQUEST ')['rc'] != '0', 'a bad prime from the server is refused')
    t.eq([x for x in srv.hub.calls if x[0] == 'request'], [], 'nothing sent')
    cid = srv.hub.peer_requests(ANN)
    sync(c)
    t.check(c.cmd('e accept %d' % cid).kv('EACCEPT ')['rc'] != '0', 'also when accepting')
    t.eq([x for x in srv.hub.calls if x[0] == 'accept'], [], 'nothing accepted')
    srv.hub.bad_prime = False
    n = configs()
    t.eq(c.cmd('e accept %d' % cid).kv('EACCEPT ')['rc'], '0', 'good one')
    sync(c)
    outgoing(t, c, srv)
    c.cmd('e rekey %d' % cid)
    sync(c)
    t.eq(configs() - n, 3, 'one getDhConfig before each new key')


# ------------------------------------------------------------------ order, loss, attacks
def wire_drop(p, text):
    """A message of the peer that the server never delivers."""
    return p.say(text, deliver=False)


@scenario('lost_reordered_repeated_resend')
def sc_resend_in(t):
    srv, c = client(t)
    cid, p = incoming(t, c, srv)
    p.say('a')
    sync(c)
    p.serve_resend = True
    wire_drop(p, 'b')
    wire_drop(p, 'c')
    d = p.say('d')
    sync(c)
    t.eq(texts(c, cid), ['a', 'b', 'c', 'd'], 'gap filled by one Resend, in order')
    asked = p.actions('resend')
    t.eq(len(asked), 1, 'one Resend')
    srv.hub.deliver(cid, d)                                  # repeated
    srv.hub.deliver(cid, p.again(1))
    sync(c)
    t.eq(texts(c, cid), ['a', 'b', 'c', 'd'], 'duplicates dropped')
    t.check(stats(c)['dup'] >= 2, 'and counted')
    p.serve_resend = False
    x = p.say('e', deliver=False)
    p.say('f')
    sync(c)
    t.eq(texts(c, cid)[-1], 'd', 'f waits')
    t.eq(chat(c, cid)['wait'], '1', 'in the queue')
    srv.hub.deliver(cid, x)                                  # reordered: arrives late by itself
    sync(c)
    t.eq(texts(c, cid)[-2:], ['e', 'f'], 'both in order')
    t.eq(chat(c, cid)['wait'], '0', 'queue empty')


@scenario('second_gap_ends_the_chat')
def sc_two_gaps(t):
    srv, c = client(t)
    cid, p = incoming(t, c, srv)
    p.serve_resend = False
    wire_drop(p, 'a')
    p.say('b')
    wire_drop(p, 'c')
    p.say('d')
    sync(c)
    d = chat(c, cid)
    t.eq((d['state'], d['end']), (str(ENDED), str(END_GAP)), 'aborted')
    t.check(('discard', cid, False) in srv.hub.calls, 'discardEncryption')


@scenario('mirrored_tampered_parity_inseq')
def sc_attacks(t):
    srv, c = client(t)
    cid, p = incoming(t, c, srv)
    send(c, cid, 'mine')
    before = stats(c)
    srv.hub.deliver(cid, p.wire[-1][1])                      # our own message reflected
    good = p.say('real', deliver=False)
    for pos in (0, 9, 30, len(good) - 1):
        srv.hub.deliver(cid, good[:pos] + bytes([good[pos] ^ 1]) + good[pos + 1:])
    for n in (0, 8, 24, 39, len(good) - 16, len(good) - 1):
        srv.hub.deliver(cid, good[:n])
    sync(c)
    st = stats(c)
    t.eq(chat(c, cid)['state'], str(READY), 'garbage does not end the chat')
    t.check(st['msgkey'] > before['msgkey'] and st['length'] > before['length'] and st['key'] > before['key'], 'counted: %s' % st)
    p.out_next -= 1
    for pad in (4, 1028, 2052):                               # wrong padding under a right msg_key
        body = es.message(es.rid(), 'abc')                    # the wrapper is then 12 mod 16 long
        srv.hub.deliver(cid, p.seal(body, p.out_next, p.in_next, pad=pad))
    sync(c)
    st2 = stats(c)
    t.eq(st2['padding'], st['padding'] + 3, 'bad padding refused')
    body = es.message(es.rid(), 'forged length')
    srv.hub.deliver(cid, p.seal(body, p.out_next, p.in_next, mutate=lambda pl: struct.pack('<I', 0xfffffff0) + pl[4:]))
    sync(c)
    t.eq(stats(c)['inner'], st2['inner'] + 1, 'huge inner length')
    t.eq(texts(c, cid, 0), [], 'nothing of all this was shown')
    p.say('fine')
    sync(c)
    t.eq(texts(c, cid, 0), ['fine'], 'the chat still works')
    srv.hub.deliver(cid, p.seal(es.message(es.rid(), 'mirror'), p.out_next, p.in_next, parity=(1, 0)))
    sync(c)
    t.eq((chat(c, cid)['state'], chat(c, cid)['end']), (str(ENDED), str(END_PARITY)), 'wrong parity aborts')
    cid, p = incoming(t, c, srv)
    srv.hub.deliver(cid, p.seal(es.message(es.rid(), 'from the future'), p.out_next, 40))
    sync(c)
    t.eq(chat(c, cid)['end'], str(END_IN_SEQ), 'in_seq_no beyond what was sent')
    cid, p = incoming(t, c, srv)
    send(c, cid, 'one')
    p.say('ack')
    sync(c)
    p.in_next = 0
    p.say('going back')
    sync(c)
    t.eq(chat(c, cid)['end'], str(END_IN_SEQ), 'in_seq_no decreased')


@scenario('mtproto1_and_old_layer')
def sc_old(t):
    srv, c = client(t)
    cid, p = incoming(t, c, srv)

    def v1(key, body):
        import hashlib
        h = lambda *x: hashlib.sha1(b''.join(x)).digest()
        w = struct.pack('<I', len(body)) + body
        mk = h(w)[4:20]
        a, b = h(mk, key[0:32]), h(key[32:48], mk, key[48:64])
        cc, d = h(key[64:96], mk), h(mk, key[96:128])
        aes = a[0:8] + b[8:20] + cc[4:16]
        iv = a[8:20] + b[0:8] + cc[16:20] + d[0:8]
        w += os.urandom(-len(w) % 16)
        return struct.pack('<q', es.fingerprint(key)) + mk + es.ms.ige(w, aes, iv, True)

    srv.hub.deliver(cid, v1(p.key, es.message(es.rid(), 'old protocol')))
    sync(c)
    t.eq((stats(c)['v1'], texts(c, cid), chat(c, cid)['state']), (1, [], str(READY)), 'recognised, counted, not accepted')
    p.layer = 46
    p.say('from an old app')
    sync(c)
    t.eq(chat(c, cid)['layer'], '101', 'the highest layer seen counts')
    r = c.cmd('e request %d' % BOB).kv('EREQUEST ')
    cid = int(r['id'])
    srv.hub.peer_accepts(cid, notify=False)
    sync(c)
    p = srv.hub.peers[cid]
    p.layer = 46                                   # the wrapper of a chat that begins, the real layer inside
    p.act('layer', 144)
    p.say('hello from layer 46')
    sync(c)
    t.eq((texts(c, cid), chat(c, cid)['layer'], chat(c, cid)['state']), (['hello from layer 46'], '144', str(READY)), 'the chat lives')
    r = c.cmd('e request %d' % BOB).kv('EREQUEST ')
    cid = int(r['id'])
    srv.hub.peer_accepts(cid, notify=False)
    sync(c)
    p = srv.hub.peers[cid]
    p.layer = 46
    p.notify_layer()
    sync(c)
    d = chat(c, cid)
    t.eq((d['state'], d['end']), (str(ENDED), str(END_OLD)), 'a peer below 73 is refused')


@scenario('resend_from_the_peer')
def sc_resend_out(t):
    srv, c = client(t)
    cid, p = incoming(t, c, srv)
    send(c, cid, 'one')
    srv.hub.hold = True
    send(c, cid, 'two')
    send(c, cid, 'three')
    srv.hub.hold = False
    send(c, cid, 'four')
    sync(c)                                                  # the peer's Resend arrives, is served
    t.eq(p.texts(), ['one', 'two', 'three', 'four'], 'recovered')
    got = [m for m in p.got if 'text' in m]
    t.eq([m['seq'] for m in got], [1, 2, 3, 4], 'with their original numbers')
    by_rid = {}
    for x in sends(srv):
        by_rid.setdefault(x[2], []).append(x[3])
    t.eq(sorted(len(v) for v in by_rid.values())[-2:], [2, 2], 'the two lost ones sent twice, same random_id')
    # acknowledged messages are forgotten: asking for them ends the chat
    p.say('got all')
    sync(c)
    t.eq(chat(c, cid)['log'], '0', 'nothing kept')
    p.act('resend', 2, 2)                                    # our parity as non originator is 0
    sync(c)
    t.eq(chat(c, cid)['end'], str(END_RESEND), 'impossible to satisfy')


@scenario('resend_hostile')
def sc_resend_bad(t):
    srv, c = client(t)
    for a, b in ((0, 2000), (1, 1), (4, 2), (-2, 0)):
        cid, p = incoming(t, c, srv)
        send(c, cid, 'x')
        p.act('resend', a, b)
        sync(c)
        t.eq(chat(c, cid)['end'], str(END_RESEND), 'resend %d %d' % (a, b))


# ------------------------------------------------------------------ service messages
@scenario('ttl_read_delete_flush_typing')
def sc_service(t):
    srv, c = client(t)
    cid, p = incoming(t, c, srv)
    p.act('ttl', 30)
    p.say('will vanish', ttl=30)
    keep = es.rid()
    p.say('stays', rid=keep)
    sync(c)
    t.eq(chat(c, cid)['ttl'], '30', 'the timer of the chat')
    m = [x for x in msgs(c, cid) if x['text'] == 'will vanish'][0]
    t.eq((m['ttl'], m['timer']), ('30', '0'), 'not started before reading')
    c.cmd('e clock 100')
    sync(c, poll=False)
    t.check('will vanish' in texts(c, cid), 'unread: still there')
    c.cmd('e read %d' % cid)
    sync(c, poll=False)
    t.check([x for x in srv.hub.calls if x[0] == 'read'], 'readEncryptedHistory')
    c.cmd('e clock 140')
    c.cmd('e tick')
    t.eq(texts(c, cid), ['stays'], 'wiped after the time')
    c.cmd('e clock 0')
    send(c, cid, 'mine with timer')
    t.eq(p.got[-1]['ttl'], 30, 'we apply the timer')
    srv.hub.push({'_': 'updateEncryptedMessagesRead', 'chat_id': cid, 'max_date': int(time.time()) + 5,
                  'date': int(time.time())})
    sync(c)
    t.eq((msgs(c, cid)[-1]['read'], msgs(c, cid)[-1]['timer']), ('1', '1'), 'ours starts when read')
    t.eq(c.cmd('e ttl %d 0' % cid).kv('ETTL ')['rc'], '0', 'set timer')
    sync(c, poll=False)
    t.eq(p.actions('ttl')[-1], ('ttl', 0), 'SetMessageTTL sent')
    p.act('screenshot', [keep])
    p.act('typing')
    sync(c)
    t.eq((chat(c, cid)['shot'], chat(c, cid)['typing']), ('1', '1'), 'screenshot and typing')
    p.act('delete', [keep])
    sync(c)
    t.eq([x for x in texts(c, cid) if x == 'stays'], [], 'deleted by the peer')
    p.say('again')
    p.act('flush')
    sync(c)
    t.eq(msgs(c, cid), [], 'history flushed')
    p.act('something_new')
    p.say('after the unknown one')
    sync(c)
    t.eq((texts(c, cid), chat(c, cid)['state']), (['after the unknown one'], str(READY)), 'unknown action: number counted')


@scenario('media_and_unknown_are_unsupported')
def sc_media(t):
    srv, c = client(t)
    cid, p = incoming(t, c, srv)
    u, b = es.u32, es.tlb
    photo = u(0xf1fa8d78) + b(b'th') + u(1) + u(1) + u(2) + u(2) + u(3) + b(b'k' * 32) + b(b'i' * 32) + b(b'caption')
    attr = u(0x1cb5c415) + u(2) + u(0x15590068) + b(b'a.txt') + u(0x9852f9c6) + u(1 << 10 | 1) + u(3) + b(b't')
    doc = u(0x6abd9782) + b(b'') + u(0) + u(0) + b(b'text/plain') + es.i64(10) + b(b'k') + b(b'i') + attr + b(b'')
    p.say('with photo', media=photo, entities=[('bold', 0, 4)], reply=77)
    p.say('', media=doc)
    p.say('a link', media=u(0xe50511d8) + b(b'https://example.org'))
    p.say('mystery', media=u(0xdeadbeef) + b(b'?'))
    p.layer = 150
    data = p.make(u(0x0badf00d) + es.i64(5))
    srv.hub.deliver(cid, data)
    p.say('still alive')
    sync(c)
    m = msgs(c, cid)
    t.eq([(x['kind'], x['text']) for x in m],
         [('1', 'with photo'), ('1', ''), ('0', 'a link'), ('1', 'mystery'), ('1', ''), ('0', 'still alive')], 'kinds')
    t.eq((m[0]['media'], m[0]['reply'], m[0]['fmt']), ('f1fa8d78', '77', '1:0:4:'), 'what follows the media is read')
    t.eq((chat(c, cid)['state'], chat(c, cid)['newer']), (str(READY), '1'), 'not a failed chat; out of date flagged')


@scenario('delete_unacknowledged')
def sc_delete(t):
    srv, c = client(t)
    cid, p = incoming(t, c, srv)
    send(c, cid, 'first')
    srv.hub.hold = True
    rid = send(c, cid, 'regret')
    srv.hub.hold = False
    t.eq(c.cmd('e del %d %d' % (cid, rid)).kv('EDEL ')['rc'], '0', 'delete')
    t.eq(texts(c, cid), ['first'], 'gone here')
    sync(c)
    sync(c)
    t.eq(p.texts(), ['first'], 'the text is never sent again')
    dels = p.actions('delete')
    t.eq([d[1] for d in dels], [[rid], [rid]], 'the resent one deletes itself, then the deletion')
    t.eq([m['rid'] for m in p.got if m.get('action', ('',))[0] == 'delete'][0], rid, 'under its own random_id')
    # not sent yet at all: the queued message itself turns into the deletion
    c.cmd('e nosend 1')
    rid2 = send(c, cid, 'never leaves', do_sync=False)
    c.cmd('e del %d %d' % (cid, rid2))
    c.cmd('e nosend 0')
    sync(c)
    t.eq(p.texts(), ['first'], 'not sent')
    t.eq([m['seq'] for m in p.got], list(range(len(p.got))), 'no hole in the numbers')


# ------------------------------------------------------------------ re-keying
def fp_of(c, cid):
    return int(chat(c, cid)['keyfp'], 16)


def same_key(t, c, cid, p, what):
    t.eq(fp_of(c, cid), p.fp & 0xffffffffffffffff, what)


def talk(t, c, cid, p, tag):
    p.say('from peer ' + tag)
    sync(c)
    send(c, cid, 'from client ' + tag)
    sync(c)
    t.check('from peer ' + tag in texts(c, cid, 0), 'client reads ' + tag)
    t.check('from client ' + tag in p.texts(), 'peer reads ' + tag)


@scenario('rekey_by_client_after_100')
def sc_rekey_client(t):
    srv, c = client(t)
    cid, p = incoming(t, c, srv)
    old, vis = p.fp, chat(c, cid)['vis']
    for i in range(101):
        p.say('m%d' % i, deliver=True)
    sync(c)
    for _ in range(4):
        sync(c)
    t.eq(len(p.actions('request_key')), 1, 'one exchange')
    t.eq(len(p.actions('commit_key')), 1, 'committed')
    t.check(p.fp != old, 'new key')
    same_key(t, c, cid, p, 'both on it')
    talk(t, c, cid, p, 'after')
    d = chat(c, cid)
    t.eq((d['old'], d['rk'], d['vis']), ('0', '0', vis), 'old key wiped, picture unchanged')


@scenario('rekey_after_a_week_by_client')
def sc_rekey_week(t):
    srv, c = client(t)
    cid, p = incoming(t, c, srv)
    talk(t, c, cid, p, 'before')
    old = p.fp
    c.cmd('e clock %d' % (8 * 86400))
    for _ in range(5):
        sync(c)
    t.check(p.fp != old, 'changed after a week')
    same_key(t, c, cid, p, 'both')
    talk(t, c, cid, p, 'after')


@scenario('rekey_started_by_peer')
def sc_rekey_peer(t):
    srv, c = client(t)
    cid, p = incoming(t, c, srv)
    old = p.fp
    p.start_rekey()
    for _ in range(4):
        sync(c)
    t.check(p.fp != old and len(p.actions('accept_key')) == 1, 'accepted and switched')
    same_key(t, c, cid, p, 'both')
    t.eq(len(p.actions('noop')), 1, 'noop after the commit')
    talk(t, c, cid, p, 'after')
    t.eq(chat(c, cid)['old'], '0', 'old key gone')


@scenario('rekey_concurrent_both_orders')
def sc_rekey_both(t):
    srv, c = client(t)
    for name, peer_id in (('peer larger', 2 ** 63 - 5), ('client larger', -2 ** 63 + 5)):
        cid, p = incoming(t, c, srv)
        old = p.fp
        c.cmd('e rekey %d' % cid)
        data = p.start_rekey(exchange_id=peer_id, deliver=False)
        c.cmd('sync')                                        # ours goes out, theirs is on its way
        srv.hub.deliver(cid, data)
        for _ in range(5):
            sync(c)
        t.check(p.fp != old, name + ': a key was agreed')
        same_key(t, c, cid, p, name + ': the same one')
        t.eq(chat(c, cid)['rk'], '0', name + ': nothing left running')
        t.eq(len(p.actions('accept_key')) + len(p.actions('commit_key')), 1, name + ': one exchange only')
        talk(t, c, cid, p, name)


@scenario('rekey_abort_lost_commit_and_bad_values')
def sc_rekey_edge(t):
    srv, c = client(t)
    cid, p = incoming(t, c, srv)
    p.auto_rekey = False
    c.cmd('e rekey %d' % cid)
    sync(c)
    ex = p.actions('request_key')[0][1]
    p.act('abort_key', ex)
    sync(c)
    t.eq(chat(c, cid)['rk'], '0', 'aborted')
    p.act('accept_key', ex, es.b256(es.G ** 2000 % es.PRIME), 1)
    sync(c)
    t.eq(chat(c, cid)['state'], str(READY), 'a late accept is ignored')
    # the commit of the peer is lost: the first message under the new key switches
    p.auto_rekey = True
    real = srv.hub.deliver
    p.hold_commit = True

    def lossy(cid_, data, **kw):
        if p.hold_commit and p.log and p.log[max(p.log)][1][12:16] == es.u32(es.ACT['commit_key']):
            p.hold_commit = False
            return None
        return real(cid_, data, **kw)

    srv.hub.deliver = lossy
    old = p.fp
    p.start_rekey()
    for _ in range(4):
        sync(c)
    t.check(p.fp != old, 'peer committed')
    p.say('under the new key')
    for _ in range(4):
        sync(c)
    srv.hub.deliver = real
    t.check('under the new key' in texts(c, cid), 'read after the gap')
    same_key(t, c, cid, p, 'switched')
    t.eq((chat(c, cid)['rk'], chat(c, cid)['old']), ('0', '0'), 'commit resent, old key gone')
    talk(t, c, cid, p, 'after')
    p.auto_rekey = False
    p.act('request_key', 99, es.b256(1))
    sync(c)
    t.eq(chat(c, cid)['end'], str(END_DH), 'bad g_a in a re-key')
    cid, p = incoming(t, c, srv)
    p.auto_rekey = False
    c.cmd('e rekey %d' % cid)
    sync(c)
    p.act('accept_key', p.actions('request_key')[0][1], es.b256(pow(es.G, 1 << 2000, es.PRIME)), 7)
    sync(c)
    t.eq(chat(c, cid)['end'], str(END_FP), 'bad fingerprint in a re-key')


# ------------------------------------------------------------------ crashes, qts, storage
@scenario('kill_between_save_and_send')
def sc_kill(t):
    srv, c = client(t)
    cid, p = incoming(t, c, srv)
    c.cmd('e nosend 1')
    rid = send(c, cid, 'survives', do_sync=False)
    c.p.kill()
    c.p.wait()
    t.eq(p.texts(), [], 'never left')
    c = t.attach()
    c.cmd('sync')
    on(c)
    sync(c)
    t.eq(p.texts(), ['survives'], 'sent after the restart')
    t.eq(p.got[-1]['rid'], rid, 'same random_id')


@scenario('lost_reply_sends_the_same_bytes')
def sc_lost_reply(t):
    srv, c = client(t)
    cid, p = incoming(t, c, srv)
    srv.hub.fail_send.append((500, 'INTERNAL', True))
    n = len(sends(srv))
    rid = send(c, cid, 'once')
    c.close()
    c = t.attach()
    c.cmd('sync')
    on(c)
    sync(c)
    mine = [x for x in sends(srv)[n:] if x[2] == rid]
    t.eq((len(mine), mine[0][3] == mine[-1][3]), (2, True), 'identical')
    t.eq(p.texts(), ['once'], 'the peer drops the repetition')


@scenario('restart_catches_up_with_qts')
def sc_restart(t):
    srv, c = client(t)
    cid, p = incoming(t, c, srv)
    p.say('live')
    sync(c)
    have = srv.hub.qts
    c.close()
    srv.hub.offline = True
    for i in range(5):
        p.say('while away %d' % i)
    other = srv.hub.peer_requests(BOB)
    srv.hub.offline = False
    srv.hub.slice_size = 2
    srv.hub.too_long = 1
    n = len(srv.hub.diff_calls)
    c = t.attach()
    c.cmd('sync')
    on(c)
    sync(c)
    t.eq(texts(c, cid), ['live'] + ['while away %d' % i for i in range(5)], 'caught up over slices')
    t.eq(srv.hub.diff_calls[n][0], have, 'asked from the stored qts')
    t.eq(chat(c, other)['state'], str(REQUESTED), 'the request made meanwhile')
    t.eq(srv.hub.acked[-1], srv.hub.qts, 'acknowledged')
    t.check(events(c), 'and announced')
    # a gap in qts while connected
    srv.hub.slice_size = 0
    data = p.make(es.message(es.rid(), 'unpushed'))
    srv.hub.deliver(cid, data, push=False)
    p.say('pushed after it')
    sync(c)
    t.eq(texts(c, cid)[-2:], ['unpushed', 'pushed after it'], 'qts gap filled by getDifference')


@scenario('screens_events_and_names')
def sc_screens(t):
    srv, c = client(t)
    c.cmd('events')
    cid = srv.hub.peer_requests(ANN)
    sync(c)
    ev = events(c)
    t.eq([(e['secret'], e['text'], e['title'], e['peer']) for e in ev], [('2', '', '', 'none:0')], 'a request is announced, without names')
    sync(c)
    t.eq(events(c), [], 'once')
    c.cmd('e accept %d' % cid)
    sync(c)
    p = srv.hub.peers[cid]
    c.cmd('e show %d' % cid)
    p.say('on screen')
    sync(c)
    t.eq(events(c), [], 'nothing about the chat on screen')
    c.cmd('e show 0')
    p.say('not on screen')
    sync(c)
    t.eq([e['secret'] for e in events(c)], ['1'], 'announced again')


@scenario('name_of_a_secret_peer_survives_restart')
def sc_names(t):
    srv, c = client(t)
    cid = srv.hub.peer_requests(ANN)
    sync(c)
    before = c.cmd('user %d' % ANN).lines
    c.close()
    c = t.attach()
    t.eq(c.cmd('user %d' % ANN).lines, before, 'the person is still known')


@scenario('nothing_acknowledged_that_is_not_stored')
def sc_disk(t):
    srv, c = client(t)
    cid, p = incoming(t, c, srv)
    acked = list(srv.hub.acked)
    block = t.store_file('e2e.lgc.tmp')
    os.mkdir(block)
    open(os.path.join(block, 'x'), 'w').close()
    p.say('cannot be saved')
    c.cmd('poll 250')
    c.cmd('sync')
    t.eq(srv.hub.acked, acked, 'no receivedQueue')
    t.eq(c.cmd('e list').kv('E2E ')['status'], '4', 'I/O state reported')
    t.check(c.cmd('e send %d y' % cid).kv('ESEND ')['rc'] != '0', 'no send that cannot be stored')
    n = len(sends(srv))
    c.p.kill()
    c.p.wait()
    shutil.rmtree(block)
    c = t.attach()
    c.cmd('sync')
    on(c)
    sync(c)
    t.eq(len(sends(srv)), n, 'nothing left the device that was not stored')
    t.eq(texts(c, cid), ['cannot be saved'], 'fetched again')
    t.eq(srv.hub.acked[-1], srv.hub.qts, 'then acknowledged')


@scenario('unreadable_file_logout_and_reset')
def sc_file(t):
    srv, c = client(t)
    cid, p = incoming(t, c, srv)
    p.say('secret text')
    sync(c)
    path = t.store_file('e2e.lgc')
    raw = open(path, 'rb').read()
    t.check(b'secret text' not in raw and p.key not in raw, 'sealed')
    c.close()
    bad = raw[:-1] + bytes([raw[-1] ^ 1])
    open(path, 'wb').write(bad)
    c = t.attach()
    c.cmd('sync')
    r = c.cmd('e on')
    t.eq(r.kv('EON ')['status'], '3', 'unreadable')
    p.say('x')
    sync(c)
    t.eq(open(path, 'rb').read(), bad, 'never overwritten')
    t.eq(c.cmd('e reset').kv('ERESET ')['status'], '2', 'the user resets')
    t.eq(chats(c), [], 'empty')
    cid, p = incoming(t, c, srv)
    t.check(os.path.exists(path), 'written again')
    c.cmd('logout')
    t.check(not os.path.exists(path) and not os.path.exists(t.store_file('e2e.key')), 'logout removes file and key')


@scenario('server_logout_wipes')
def sc_revoked(t):
    srv, c = client(t)
    cid, p = incoming(t, c, srv)
    path = t.store_file('e2e.lgc')
    for k in srv.keys.values():
        k.revoked = 'SESSION_REVOKED'
    c.cmd('e send %d x' % cid)
    c.cmd('sync')
    t.check(not os.path.exists(path), 'the file is gone with the account')


@scenario('not_enabled_ignores_requests')
def sc_off(t):
    srv = server(t)
    c = t.start(srv)
    srv.hub.peer_requests(ANN)
    c.cmd('poll 300')
    c.cmd('sync')
    t.eq(c.cmd('e list').kv('E2E ')['count'], '0', 'nothing')
    t.eq([x for x in srv.hub.calls], [], 'no request made')
    t.eq(srv.hub.diff_calls, [], 'no getDifference')


if __name__ == '__main__':
    sys.exit(tc.main())
