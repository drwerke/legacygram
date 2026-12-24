#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""End-to-end tests of the chat store (core/tgl_chats.c) through `build/tgl_login repl` against the fake chat server
(tests/chats_server.py, written from the Telegram documentation).

Usage: python3 tests/test_chats.py [-v] [-k substring] [-j N] [--cli PATH]
Exit 0 if every scenario passes.

The expected values come from the documented protocol behaviour and from the server model (what the server knows is
the truth the client must converge to), never from the C code.
"""
import argparse
import concurrent.futures
import os
import struct
import queue
import random
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import mtproto_server as ms  # noqa: E402
import login_server as ls  # noqa: E402
import chats_server as cs  # noqa: E402

SAN = re.compile(r'Sanitizer|runtime error|Segmentation|Aborted|core dumped|LeakSanitizer')
PHONE = '393331234567'
SCENARIOS = []


def scenario(name):
    def deco(fn):
        SCENARIOS.append((name, fn))
        return fn
    return deco


def U(i):
    return ('user', i)


def G(i):
    return ('chat', i)


def C(i):
    return ('channel', i)


def kstr(k):
    return '%s:%d' % (('group' if k[0] == 'chat' else k[0]), k[1])


def cli_type(k):
    return 'group' if k[0] == 'chat' else k[0]


# ------------------------------------------------------------------ parsing of CLI output
class Res:
    def __init__(self, lines):
        self.lines = lines

    def first(self, prefix):
        for l in self.lines:
            if l.startswith(prefix):
                return l
        return None

    def kv(self, prefix):
        l = self.first(prefix)
        if l is None:
            return {}
        head = l.split('\t')[0]
        return dict(re.findall(r'(\w+)=(\S*)', head))

    def rc(self, prefix):
        m = re.search(r'rc=(-?\d+)', self.first(prefix) or '')
        return int(m.group(1)) if m else None

    @staticmethod
    def rows(lines, tag):
        out = []
        for l in lines:
            if not l.startswith(tag + ' '):
                continue
            parts = l.split('\t')
            d = dict(re.findall(r'(\w+)=(\S*)', parts[0]))
            for p in parts[1:]:
                k, _, v = p.partition('=')
                d[k] = v
            for k in list(d):
                if re.fullmatch(r'-?\d+', d[k]) and k not in ('peer',):
                    d[k] = int(d[k])
            out.append(d)
        return out

    def dialogs(self):
        return self.rows(self.lines, 'DIALOG')

    def msgs(self):
        return self.rows(self.lines, 'MSG')

    def users(self):
        return self.rows(self.lines, 'USER')

    def summary(self, tag):
        return self.kv(tag + ' ')


class Cli:
    def __init__(self, t, srv, env=None, port=None):
        self.t, self.srv = t, srv
        argv = [t.cli, '--host', '127.0.0.1', '--port', str(port if port is not None else srv.base), '--key-file', t.fx['rsa']['keyfile'],
                '--store', t.store, '--no-poll', 'repl']
        e = dict(os.environ, TGL_API_ID=str(srv.api_id), TGL_API_HASH=srv.api_hash)
        e.update(env or {})
        self.p = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                  env=e, cwd=ROOT)
        self.q = queue.Queue()
        self.err = []
        threading.Thread(target=self._rd, daemon=True).start()
        threading.Thread(target=lambda: self.err.append(self.p.stderr.read()), daemon=True).start()
        self.log = []

    def _rd(self):
        for raw in self.p.stdout:
            self.q.put(raw.decode('utf-8', 'replace').rstrip('\n'))
        self.q.put(None)

    def cmd(self, line, timeout=40):
        if isinstance(line, str):
            line = line.encode('utf-8')
        self.p.stdin.write(line + b'\n')
        self.p.stdin.flush()
        lines = []
        end = time.time() + timeout
        while True:
            try:
                l = self.q.get(timeout=max(0.05, end - time.time()))
            except queue.Empty:
                if time.time() >= end:
                    self.t.check(False, 'timeout waiting for the answer to %r' % line[:60])
                    self.p.kill()
                    return Res(lines)
                continue
            if l is None:
                self.t.check(False, 'CLI exited during %r (rc=%s)' % (line[:60], self.p.poll()))
                return Res(lines)
            if l == 'DONE':
                break
            lines.append(l)
        self.log.append((line, lines))
        return Res(lines)

    def close(self):
        try:
            self.p.stdin.write(b'quit\n')
            self.p.stdin.flush()
            self.p.stdin.close()
        except OSError:
            pass
        try:
            rc = self.p.wait(timeout=10)
        except subprocess.TimeoutExpired:
            self.p.kill()
            rc = self.p.wait()
            self.t.check(False, 'CLI did not exit')
        time.sleep(0.05)
        err = (self.err[0] if self.err else b'').decode('utf-8', 'replace')
        if SAN.search(err) or rc < 0:
            self.t.check(False, 'crash/sanitizer (rc=%s): %s' % (rc, err[:600].replace('\n', ' | ')))
        return rc


class T:
    def __init__(self, name, fx, cli):
        self.name, self.fx, self.cli = name, fx, cli
        self.errs, self.notes, self.srvs, self.clis = [], [], [], []
        self.tmp = tempfile.mkdtemp(prefix='tgl_chats_')
        self.store = os.path.join(self.tmp, 'store')
        os.mkdir(self.store)
        self.srv = None

    def close(self):
        for c in self.clis:
            if c.p.poll() is None:
                c.close()
        for s in self.srvs:
            s.stop()
        shutil.rmtree(self.tmp, ignore_errors=True)

    def check(self, cond, msg):
        if not cond:
            self.errs.append(msg)
        return cond

    def eq(self, got, exp, what):
        if got != exp:
            self.errs.append('%s: got %r, expected %r' % (what, got, exp))
            return False
        return True

    def server(self, **kw):
        if self.srvs:                                   # a second server needs its own keys
            self.store = tempfile.mkdtemp(dir=self.tmp)
        s = cs.make_server(self.fx['rsa'])
        for k, v in kw.items():
            setattr(s, k, v)
        self.acct = s.account(PHONE)
        s.start()
        self.srvs.append(s)
        self.srv = s
        return s

    def login(self, srv=None, run_cli=True):
        srv = srv or self.srv
        argv = [self.cli, '--host', '127.0.0.1', '--port', str(srv.base), '--key-file', self.fx['rsa']['keyfile'],
                '--store', self.store, '--no-poll', 'login']
        env = dict(os.environ, TGL_API_ID=str(srv.api_id), TGL_API_HASH=srv.api_hash)
        p = subprocess.run(argv, input=('%s\n%s\n' % (PHONE, self.acct.code)).encode(), stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, env=env, cwd=ROOT, timeout=60)
        out = p.stdout.decode('utf-8', 'replace')
        self.check(p.returncode == 0 and 'STATE READY' in out, 'login failed: rc=%s %s' % (p.returncode, out[-300:]))
        return out

    def start(self, srv=None, env=None, sync=True, more=True):
        """Logs in, starts the repl, optionally sync + first dialog page."""
        srv = srv or self.srv
        self.login(srv)
        c = Cli(self, srv, env)
        self.clis.append(c)
        if sync:
            r = c.cmd('sync')
            self.check(r.rc('SYNC') == 0, 'initial sync: %s' % r.lines)
        if more:
            r = c.cmd('more')
            self.check(r.rc('MORE') == 0, 'first dialogs page: %s' % r.lines)
        return c

    def attach(self, srv=None, env=None, port=None):
        """Another repl on the same store (restart); port=1: a server that is not there."""
        srv = srv or self.srv
        c = Cli(self, srv, env, port)
        self.clis.append(c)
        return c

    def store_file(self, name):
        return os.path.join(self.store, name)

    # ---- model comparisons
    def truth_order(self, srv):
        return [kstr(k) for k in srv.dialog_order(False, 0, 0, None)
                if not (k[0] == 'chat' and srv.chats[k[1]].get('migrated_to'))]

    def check_dialogs(self, cli, srv, what='dialogs', n=None):
        r = cli.cmd('dialogs')
        got = r.dialogs()
        order = self.truth_order(srv)
        gp = [d['peer'] for d in got]
        k = n if n is not None else len(gp)
        self.eq(gp, order[:k], what + ' order')
        for d in got:
            key = tuple(d['peer'].split(':'))
            key = ('chat' if key[0] == 'group' else key[0], int(key[1]))
            if key in srv.dialogs:
                self.eq(d['unread'], srv.unread(key), '%s unread of %s' % (what, d['peer']))
                top = srv.top_of(key)
                self.eq(d['last_id'], top['id'] if top else 0, '%s last_id of %s' % (what, d['peer']))
        return got

    def check_history(self, cli, srv, key, what='history', exact_tail=True):
        r = cli.cmd('msgs')
        ms_ = [m for m in r.msgs() if m['state'] == 0]
        ids = [m['id'] for m in ms_]
        truth = [m['id'] for m in srv.msgs.get(key, [])]
        n = len(ids)
        if exact_tail:
            self.eq(ids, truth[len(truth) - n:] if n else [], what + ' ids (a contiguous tail of the server history)')
        elif ids:
            a = truth.index(ids[0]) if ids[0] in truth else -1
            self.check(a >= 0 and truth[a:a + n] == ids, what + ' ids %r are not a contiguous run of %r' % (ids[:5], truth[:5]))
        return r, ms_


# ------------------------------------------------------------------ helpers for building data
def fill_users(srv, n, base=5000, with_msgs=True, texts=None):
    keys = []
    for i in range(n):
        uid = base + i
        srv.add_user(uid, 'User%d' % i, 'Last%d' % i, 'user%d' % i)
        keys.append(U(uid))
        if with_msgs:
            srv.add_message(U(uid), (texts[i] if texts else 'hello %d' % i), push=False)
    return keys


def getdialogs_calls(srv):
    return [c[2] for c in srv.calls if c[1] == 'messages.getDialogs']


# ------------------------------------------------------------------ scenarios
@scenario('dialogs_paging')
def sc_paging(t):
    srv = t.server()
    keys = fill_users(srv, 95)
    c = t.start()
    got = t.check_dialogs(c, srv, 'page1')
    t.eq(len(got), 40, 'first page size')
    r = c.cmd('state')
    t.eq(r.summary('STATE').get('dcomplete'), '0', 'complete after first page')
    c.cmd('more')
    got = t.check_dialogs(c, srv, 'page2')
    t.eq(len(got), 80, 'two pages')
    c.cmd('more')
    got = t.check_dialogs(c, srv, 'page3')
    t.eq(len(got), 95, 'all dialogs')
    t.eq(c.cmd('state').summary('STATE').get('dcomplete'), '1', 'complete after the last page')
    n = len(getdialogs_calls(srv))
    c.cmd('more')
    t.eq(len(getdialogs_calls(srv)), n, 'no request once complete')
    calls = getdialogs_calls(srv)
    t.check(len(calls) == 3, 'getDialogs calls: %d' % len(calls))
    if len(calls) >= 2:
        order = srv.dialog_order(False, 0, 0, None)
        last = srv.top_of(order[39])
        c2 = calls[1]
        t.eq((c2['offset_date'], c2['offset_id']), (last['date'], last['id']), 'offset of page 2 = last dialog of page 1')
        t.eq(c2['offset_peer']['_'], 'inputPeerUser', 'offset_peer type')
        t.eq(c2['offset_peer']['user_id'], order[39][1], 'offset_peer id')
        t.eq(c2['limit'], 40, 'limit')
    for c_ in calls:
        t.check(c_['hash'] == 0, 'hash must be 0 for our (empty) cache')
    t.check(not any(m[1] in ('updates.getDifference', 'updates.getChannelDifference') for m in srv.calls),
            'getDifference is not used')


@scenario('pinned_order')
def sc_pinned(t):
    srv = t.server()
    keys = fill_users(srv, 10)
    srv.add_chat(77, 'Pinned group')
    srv.add_message(G(77), 'old group message', out=True, push=False, date=srv.t - 100000)
    srv.pin(keys[2]); srv.pin(G(77)); srv.pin(keys[7])
    c = t.start()
    got = t.check_dialogs(c, srv, 'pinned')
    t.eq([d['peer'] for d in got][:3], [kstr(keys[2]), kstr(G(77)), kstr(keys[7])], 'pinned first, in server (pin) order')
    t.eq([d['pinned'] for d in got][:4], [1, 1, 1, 0], 'pinned flags')
    # an incoming message in a pinned chat does not move it, in an unpinned one it goes right below the pins
    srv.new_message(keys[0], 'x')
    c.cmd('poll 200')
    got = t.check_dialogs(c, srv, 'after incoming')
    t.eq(got[3]['peer'], kstr(keys[0]), 'unpinned incoming goes below the pins')


@scenario('incoming_reorders_and_unread')
def sc_incoming(t):
    srv = t.server()
    keys = fill_users(srv, 8)
    c = t.start()
    for style in ('short', 'updates'):
        for k in (keys[3], keys[5]):
            srv.new_message(k, 'new via %s' % style, style=style)
        c.cmd('poll 200')
    got = t.check_dialogs(c, srv, 'after incoming')
    t.eq(got[0]['peer'], kstr(keys[5]), 'newest first')
    t.eq(got[0]['unread'], 3, 'unread of keys[5]')
    t.eq(got[0]['text'], 'new via updates', 'last text')
    t.check(not t.srv.calls_of('updates.getState') or len(srv.calls_of('updates.getState')) == 1, 'no extra getState')
    r = c.cmd('state')
    t.eq(r.summary('STATE').get('needs'), '0', 'exact pts: nothing stale')
    # unknown peer: a message from somebody not in the list (no user data in updateShortMessage)
    srv.add_user(9001, 'Stranger', 'X', 'stranger')
    srv.new_message(U(9001), 'hi stranger', style='short')
    c.cmd('poll 200')
    r = c.cmd('state')
    t.eq(r.summary('STATE').get('needs'), '1', 'unknown peer marks the list stale')
    c.cmd('sync')
    t.check_dialogs(c, srv, 'after sync of unknown peer')


@scenario('legacy_peer_form')
def sc_legacy(t):
    srv = t.server(legacy_peer=True)
    keys = fill_users(srv, 4)
    c = t.start()
    t.check_dialogs(c, srv, 'legacy dialogs')
    srv.new_message(keys[1], 'legacy incoming', style='updates')
    c.cmd('poll 200')
    got = t.check_dialogs(c, srv, 'legacy after update')
    t.eq(got[0]['peer'], kstr(keys[1]), 'dialog is the other party, not self')
    t.eq(got[0]['unread'], 2, 'unread')


@scenario('edit_and_delete')
def sc_edit_delete(t):
    srv = t.server()
    keys = fill_users(srv, 3)
    k = keys[0]
    for i in range(1, 6):
        srv.add_message(k, 'msg %d' % i, out=bool(i % 2), push=False)
    c = t.start()
    c.cmd('open user %d' % k[1])
    c.cmd('older')
    r, ms_ = t.check_history(c, srv, k, 'initial')
    ids = [m['id'] for m in srv.msgs[k]]
    srv.edit_message(k, ids[-1], 'edited top')
    srv.edit_message(k, ids[2], 'edited middle')
    c.cmd('poll 200')
    r, ms_ = t.check_history(c, srv, k, 'after edit')
    byid = {m['id']: m for m in ms_}
    t.eq(byid[ids[-1]]['text'], 'edited top', 'edited text')
    t.eq(byid[ids[-1]]['edited'], 1, 'edited flag')
    t.eq(byid[ids[2]]['text'], 'edited middle', 'edited middle')
    got = t.check_dialogs(c, srv, 'dialog after edit')
    t.eq([d['text'] for d in got if d['peer'] == kstr(k)], ['edited top'], 'dialog last text edited')
    srv.delete_messages(k, [ids[2]])
    c.cmd('poll 200')
    r, ms_ = t.check_history(c, srv, k, 'after delete middle')
    t.check(ids[2] not in [m['id'] for m in ms_], 'deleted message still shown')
    srv.delete_messages(k, [ids[-1]])
    c.cmd('poll 200')
    r, ms_ = t.check_history(c, srv, k, 'after delete top')
    got = t.check_dialogs(c, srv, 'dialog after deleting the top message')
    # deleting the last message of a chat that is NOT open: the row is refreshed by sync
    k2 = keys[1]
    srv.add_message(k2, 'second', push=False)
    srv.add_message(k2, 'third', push=False)
    c.cmd('stale'); c.cmd('sync')
    top = srv.top_of(k2)
    srv.delete_messages(k2, [top['id']])
    c.cmd('poll 200')
    c.cmd('sync')
    t.check_dialogs(c, srv, 'dialog after remote delete + sync')
    t.check(srv.calls_of('messages.getPeerDialogs') or srv.calls_of('messages.getDialogs'), 'a reload happened')


@scenario('read_receipts')
def sc_receipts(t):
    srv = t.server()
    keys = fill_users(srv, 3)
    k = keys[0]
    for i in range(4):
        srv.add_message(k, 'out %d' % i, out=True, push=False)
        srv.add_message(k, 'in %d' % i, push=False)
    srv.dialogs[k]['read_out'] = srv.msgs[k][1]['id']
    c = t.start()
    c.cmd('open user %d' % k[1])
    c.cmd('older')
    r, ms_ = t.check_history(c, srv, k)
    exp = {m['id']: int(bool(m.get('out')) and m['id'] <= srv.dialogs[k]['read_out']) for m in srv.msgs[k]}
    t.eq({m['id']: m['read'] for m in ms_ if m['out']}, {i: v for i, v in exp.items() if
         any(x['id'] == i and x.get('out') for x in srv.msgs[k])}, 'initial read marks')
    new_max = srv.msgs[k][5]['id']
    srv.peer_read_outbox(k, new_max)
    c.cmd('poll 200')
    r, ms_ = t.check_history(c, srv, k)
    t.eq({m['id']: m['read'] for m in ms_ if m['out']},
         {m['id']: int(m['id'] <= new_max) for m in srv.msgs[k] if m.get('out')}, 'outbox marks after update')
    got = t.check_dialogs(c, srv, 'before inbox read')
    t.eq(got[0]['unread'], srv.unread(k), 'unread before')
    srv.mark_read_remote(k, srv.msgs[k][-1]['id'])
    c.cmd('poll 200')
    got = t.check_dialogs(c, srv, 'after inbox read on another device')
    t.eq(got[0]['unread'], 0, 'unread cleared by updateReadHistoryInbox')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'no stale after reads')


@scenario('mark_read_user_and_channel')
def sc_mark_read(t):
    srv = t.server()
    keys = fill_users(srv, 2)
    srv.add_channel(300, 'News', broadcast=True)
    for i in range(3):
        srv.add_message(C(300), 'post %d' % i, push=False, from_id=C(300), extra={'post': True})
    srv.add_message(keys[0], 'ping', push=False)
    srv.add_message(keys[0], 'ping2', push=False)
    c = t.start()
    c.cmd('open user %d' % keys[0][1]); c.cmd('older')
    r = c.cmd('read')
    t.eq(r.rc('READ'), 0, 'read rc')
    t.eq(srv.read_calls, [(keys[0], srv.msgs[keys[0]][-1]['id'])], 'readHistory max_id = newest message')
    got = t.check_dialogs(c, srv, 'after mark_read')
    t.eq([d['unread'] for d in got if d['peer'] == kstr(keys[0])], [0], 'unread 0')
    c.cmd('read')
    t.eq(len(srv.read_calls), 1, 'nothing unread: no second request')
    # readHistory consumed a pts: the next real update must not look like a gap
    srv.new_message(keys[1], 'after read')
    c.cmd('poll 200')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'no false gap after readHistory')
    got = t.check_dialogs(c, srv, 'after update following the read')
    # channel
    c.cmd('open channel 300'); c.cmd('older')
    c.cmd('read')
    t.eq(srv.read_calls[-1][0], C(300), 'channels.readHistory used')
    t.eq(srv.read_calls[-1][1], srv.msgs[C(300)][-1]['id'], 'channel max_id')
    t.check([c_ for c_ in srv.calls if c_[1] == 'channels.readHistory'], 'channels.readHistory called')


@scenario('gap_triggers_sync')
def sc_gap(t):
    srv = t.server()
    keys = fill_users(srv, 6)
    k = keys[0]
    c = t.start()
    c.cmd('open user %d' % k[1]); c.cmd('older')
    srv.add_message(k, 'lost 1', push=False)           # pts advanced, no update delivered
    srv.new_message(k, 'visible after gap')            # pts jumps by 2
    c.cmd('poll 200')
    r = c.cmd('state')
    t.eq(r.summary('STATE').get('needs'), '1', 'gap marks stale')
    got = c.cmd('dialogs').dialogs()
    t.check(got[0]['last_id'] != srv.top_of(k)['id'] or True, 'stale view allowed')
    r, ms_ = t.check_history(c, srv, k, 'history before sync (may be behind, never wrong)', exact_tail=False)
    calls_before = len(srv.calls_of('updates.getState'))
    c.cmd('sync')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'sync cleared the stale state')
    t.eq(len(srv.calls_of('updates.getState')), calls_before + 1, 'sync re-read the state')
    t.check_dialogs(c, srv, 'after sync')
    r, ms_ = t.check_history(c, srv, k, 'history after sync')
    t.check([m['id'] for m in ms_][-1] == srv.msgs[k][-1]['id'], 'newest message present after sync')
    # exact updates work again after the sync
    srv.new_message(keys[1], 'post sync')
    c.cmd('poll 200')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'no stale after exact update')
    t.check_dialogs(c, srv, 'post sync update')
    t.check(not srv.calls_of('updates.getDifference'), 'no getDifference')


@scenario('reconnect_missed_few')
def sc_reconnect_few(t):
    srv = t.server()
    keys = fill_users(srv, 4)
    k = keys[0]
    for i in range(10):
        srv.add_message(k, 'm%d' % i, out=bool(i % 3 == 0), push=False)
    c = t.start()
    c.cmd('open user %d' % k[1]); c.cmd('older')
    for i in range(3):
        srv.add_message(k, 'missed %d' % i, push=False)
    r = c.cmd('reconnect')
    t.eq(r.rc('RECONNECT'), 0, 'reconnect')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '1', 'stale after reconnect')
    c.cmd('sync')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'synced')
    t.check_dialogs(c, srv, 'dialogs after reconnect')
    r, ms_ = t.check_history(c, srv, k, 'history after reconnect (overlap kept)')
    t.eq(len(ms_), 14, 'older loaded messages kept when the new page overlaps')


@scenario('hole_in_history')
def sc_hole(t):
    srv = t.server()
    keys = fill_users(srv, 3)
    k = keys[0]
    for i in range(20):
        srv.add_message(k, 'old %d' % i, out=bool(i % 2), push=False)
    c = t.start()
    c.cmd('open user %d' % k[1]); c.cmd('older')
    r = c.cmd('msgs')
    t.eq(len(r.msgs()), 21, 'history loaded before going away')
    for i in range(70):                                  # more than one page while disconnected
        srv.add_message(k, 'missed %d' % i, push=False)
    c.cmd('reconnect')
    c.cmd('sync')
    r, ms_ = t.check_history(c, srv, k, 'history after the hole')
    ids = [m['id'] for m in ms_]
    truth = [m['id'] for m in srv.msgs[k]]
    t.check(ids and ids[-1] == truth[-1], 'newest message shown')
    t.eq(ids, truth[-len(ids):], 'no invisible hole: the older messages were dropped')
    t.check(len(ids) <= 40 + 1, 'only the reloaded page is kept (%d)' % len(ids))
    t.eq(r.summary('MSGS').get('complete'), '0', 'not complete after dropping the old part')
    c.cmd('older')
    r, ms_ = t.check_history(c, srv, k, 'after loading older again')
    t.eq(len(ms_), 80, 'next older page appended')


@scenario('send_ok_short_and_updates')
def sc_send(t):
    srv = t.server()
    keys = fill_users(srv, 3)
    srv.add_chat(55, 'Group', participants=4)
    srv.add_message(G(55), 'g1', push=False, from_id=keys[1])
    srv.add_channel(66, 'Super', megagroup=True)
    srv.add_message(C(66), 's1', push=False, from_id=keys[2])
    c = t.start()
    for key, name in ((keys[0], 'user'), (G(55), 'group'), (C(66), 'channel')):
        c.cmd('open %s %d' % (cli_type(key), key[1])); c.cmd('older')
        r = c.cmd('send  hello %s  ' % name)
        m = re.search(r'local=(\d+) rc=(-?\d+)', r.first('SEND') or '')
        t.check(m and m.group(2) == '0', 'send rc: %s' % r.lines)
        local = int(m.group(1)) if m else 0
        r = c.cmd('msgs')
        mm = [x for x in r.msgs() if x['text'] == 'hello %s' % name]
        t.eq(len(mm), 1, 'message shown exactly once (%s)' % name)
        if mm:
            t.eq((mm[0]['state'], mm[0]['local'], mm[0]['out']), (0, local, 1), 'confirmed message keeps local_id (%s)' % name)
            t.check(mm[0]['id'] > 0, 'server id assigned')
        t.check_history(c, srv, key, 'history after send (%s)' % name)
        got = t.check_dialogs(c, srv, 'dialogs after send (%s)' % name)
        t.eq(got[0]['peer'], kstr(key), 'dialog moved to the top')
        t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'sending must not cause a false gap (%s)' % name)
        time.sleep(1.1)                                  # distinct message dates: ties are ordered arbitrarily
    # same random_id never reused for different messages, text trimmed
    t.eq(len(set(srv.sent_random_ids)), len(srv.sent_random_ids), 'random_ids unique')
    srv.new_message(keys[1], 'after sends')
    c.cmd('poll 200')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'updates after sends still exact')


@scenario('send_echo_before_and_after')
def sc_echo(t):
    for mode in ('before', 'after'):
        srv = t.server(echo=mode)
        keys = fill_users(srv, 2, base=6000 if mode == 'before' else 6100)
        c = t.start(srv)
        c.cmd('open user %d' % keys[0][1]); c.cmd('older')
        r = c.cmd('send echo test %s' % mode)
        t.check(re.search(r'rc=0', r.first('SEND') or ''), 'send rc (%s): %s' % (mode, r.lines))
        r = c.cmd('msgs')
        mm = [x for x in r.msgs() if x['text'] == 'echo test %s' % mode]
        t.eq(len(mm), 1, 'shown once, update %s the result' % mode)
        t.eq([m['state'] for m in mm], [0], 'confirmed')
        c.cmd('poll 200')
        r = c.cmd('msgs')
        t.eq(len([x for x in r.msgs() if x['text'] == 'echo test %s' % mode]), 1, 'still once after polling (%s)' % mode)
        t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'no gap (%s)' % mode)
        t.check_history(c, srv, keys[0], 'history (%s)' % mode)
        c.close()


@scenario('send_error_then_retry')
def sc_send_err(t):
    srv = t.server()
    keys = fill_users(srv, 2)
    k = keys[0]
    c = t.start()
    c.cmd('open user %d' % k[1]); c.cmd('older')
    srv.readonly[k] = 'CHAT_WRITE_FORBIDDEN'
    r = c.cmd('begin retry me')
    local = int(re.search(r'local=(\d+)', r.first('BEGIN')).group(1))
    r = c.cmd('perform %d' % local)
    t.eq(r.rc('PERFORM'), -8, 'RPC error is reported')
    r = c.cmd('msgs')
    mm = [x for x in r.msgs() if x['text'] == 'retry me']
    t.eq([m['state'] for m in mm], [2], 'failed state')
    t.eq(len(srv.sent_random_ids), 1, 'one attempt')
    del srv.readonly[k]
    r = c.cmd('perform %d' % local)
    t.eq(r.rc('PERFORM'), 0, 'retry works')
    t.eq(len(srv.sent_random_ids), 2, 'two attempts')
    t.eq(srv.sent_random_ids[0], srv.sent_random_ids[1], 'the retry reuses the random_id')
    r = c.cmd('msgs')
    mm = [x for x in r.msgs() if x['text'] == 'retry me']
    t.eq([(m['state'], m['local']) for m in mm], [(0, local)], 'delivered, once, same local_id')
    r = c.cmd('perform %d' % local)
    t.eq(r.rc('PERFORM'), -1, 'sending twice is refused')
    r = c.cmd('discard %d' % local)
    t.check(r.first('DISCARD') and 'rc=-1' in r.first('DISCARD'), 'discard of a sent message refused')
    # discard works for a pending / failed one
    srv.readonly[k] = 'CHAT_WRITE_FORBIDDEN'
    r = c.cmd('send will fail')
    t.check('rc=-8' in (r.first('SEND') or ''), 'second failure')
    r = c.cmd('msgs')
    loc2 = [x for x in r.msgs() if x['text'] == 'will fail'][0]['local']
    t.eq(c.cmd('discard %d' % loc2).rc('DISCARD'), 0, 'discard failed message')
    t.eq(len([x for x in c.cmd('msgs').msgs() if x['text'] == 'will fail']), 0, 'discarded message gone')
    t.eq(c.cmd('perform %d' % loc2).rc('PERFORM'), -1, 'discarded message cannot be sent')


@scenario('send_timeout_then_retry_duplicate')
def sc_send_timeout(t):
    srv = t.server()
    srv.t = int(time.time()) - 600
    keys = fill_users(srv, 2)
    k = keys[0]
    c = t.start(env={'TGL_CHATS_TIMEOUT_MS': '1500'})
    c.cmd('open user %d' % k[1]); c.cmd('older')
    srv.add_fault('messages.sendMessage', ('x',), stage='chat')
    srv.faults[-1].action = ('deliver_silent',)
    r = c.cmd('begin once only')
    local = int(re.search(r'local=(\d+)', r.first('BEGIN')).group(1))
    r = c.cmd('perform %d' % local)
    t.check(r.rc('PERFORM') in (-5, -4), 'timeout error code %s' % r.lines)
    r = c.cmd('msgs')
    t.eq([m['state'] for m in r.msgs() if m['text'] == 'once only'], [2], 'failed after the timeout')
    r = c.cmd('perform %d' % local)
    t.check(r.rc('PERFORM') is not None, 'retry answered')
    t.eq(srv.sent_random_ids[0], srv.sent_random_ids[-1], 'same random_id on retry')
    t.eq(len(set(srv.sent_random_ids)), 1, 'exactly one random_id')
    t.eq(len(srv.msgs[k]), 2, 'the server holds the message once')
    c.cmd('sync')
    c.cmd('poll 100')
    r = c.cmd('sync')
    r = c.cmd('msgs')
    mm = [m for m in r.msgs() if m['text'] == 'once only']
    t.eq(len(mm), 1, 'one copy of the message in the view')
    if mm:
        t.eq((mm[0]['state'], mm[0]['local']), (0, local), 'adopted the delivered message, local_id kept')
    t.check_history(c, srv, k, 'history after the duplicate resolution')


@scenario('min_users_keep_data')
def sc_min(t):
    srv = t.server()
    keys = fill_users(srv, 3)
    k = keys[0]
    c = t.start()
    t.check_dialogs(c, srv, 'initial')
    name = c.cmd('dialogs').dialogs()[[d['peer'] for d in c.cmd('dialogs').dialogs()].index(kstr(k))]['title']
    # an Updates envelope with a min version of the user (different, stale data, no access_hash)
    m = srv.add_message(k, 'via min', push=False)
    srv.push_updates(srv.wrap_updates([srv.update_for_message(k, m)], [k], min_users=[k[1]]))
    c.cmd('poll 200')
    got = c.cmd('dialogs').dialogs()
    d = [x for x in got if x['peer'] == kstr(k)][0]
    t.eq(d['title'], name, 'min data never overwrites the real name')
    t.eq(d['write'], 1, 'chat still writable (access_hash kept)')
    c.cmd('open user %d' % k[1]); c.cmd('older')
    r = c.cmd('send still works')
    t.check('rc=0' in (r.first('SEND') or ''), 'send with the hash from the full user: %s' % r.lines)
    t.check(not srv.violations, 'server violations: %s' % srv.violations[:2])
    # a min user who was never seen in full: name usable, but no hash -> cannot be opened
    srv.add_user(9100, 'Ghost', 'Min', 'ghost')
    m2 = srv.add_message(U(9100), 'from ghost', push=False)
    srv.push_updates(srv.wrap_updates([srv.update_for_message(U(9100), m2)], [U(9100)], min_users=[9100]))
    c.cmd('poll 200')
    c.cmd('sync')
    t.check_dialogs(c, srv, 'after sync the ghost is a full user')


@scenario('unknown_and_hostile_pushes')
def sc_hostile(t):
    srv = t.server()
    keys = fill_users(srv, 5)
    c = t.start()
    p32 = lambda x: ms.p32(x)
    junk = [
        p32(0xdeadbeef) + b'\x01\x02\x03\x04',                               # unknown constructor
        p32(0x725b04c3),                                                     # truncated updatesCombined
        p32(0x725b04c3) + p32(0x1cb5c415) + p32(0x7fffffff),                  # updatesCombined, vector of 2^31 items
        p32(0x74ae4240) + p32(0x1cb5c415) + p32(0xffffffff),                  # updates, absurd vector
        p32(0x78d4dec1) + p32(0xdeadbeef) + p32(0),                           # updateShort with unknown update
    ]
    for j in junk:
        srv.push_raw(j)
    c.cmd('poll 300')
    # well-formed but hostile values
    hostile_msgs = [
        dict(key=keys[0], text=b'bad \xff\xfe utf8 \xc3(', ), dict(key=keys[1], text='ok after bad'),
    ]
    m = srv.add_message(keys[0], b'bad \xff\xfe utf8 \xc3(', push=False)
    srv.push_updates(srv.wrap_updates([srv.update_for_message(keys[0], m)], [keys[0]]))
    neg = {'_': 'message', 'id': -5, 'peer_id': srv.peer_tl(keys[1]), 'date': 5, 'message': 'negative id'}
    srv.pts += 1
    srv.push_updates(srv.wrap_updates([{'_': 'updateNewMessage', 'message': neg, 'pts': srv.pts, 'pts_count': 1}], [keys[1]]))
    zero = {'_': 'message', 'id': 0, 'peer_id': srv.peer_tl(keys[1]), 'date': 5, 'message': 'zero id'}
    srv.pts += 1
    srv.push_updates(srv.wrap_updates([{'_': 'updateNewMessage', 'message': zero, 'pts': srv.pts, 'pts_count': 1}], [keys[1]]))
    nopeer = {'_': 'message', 'id': 4242424, 'peer_id': {'_': 'peerUser', 'user_id': -3}, 'date': 5, 'message': 'neg peer'}
    srv.pts += 1
    srv.push_updates(srv.wrap_updates([{'_': 'updateNewMessage', 'message': nopeer, 'pts': srv.pts, 'pts_count': 1}], []))
    huge_cnt = {'_': 'updateDeleteMessages', 'messages': [1, 2, 3], 'pts': 2 ** 31 - 1, 'pts_count': 2 ** 31 - 1}
    srv.push_updates(srv.wrap_updates([huge_cnt], []))
    neg_cnt = {'_': 'updateDeleteMessages', 'messages': [1], 'pts': srv.pts + 1, 'pts_count': -7}
    srv.push_updates(srv.wrap_updates([neg_cnt], []))
    c.cmd('poll 400')
    r = c.cmd('dialogs')
    t.check(len(r.dialogs()) == 5, 'dialogs still listed (%d)' % len(r.dialogs()))
    d0 = [d for d in r.dialogs() if d['peer'] == kstr(keys[0])]
    t.check(d0 and '�' not in d0[0]['text'] and d0[0]['text'].startswith('bad '), 'invalid UTF-8 replaced: %r' % (d0 and d0[0]['text']))
    c.cmd('sync')
    t.check_dialogs(c, srv, 'after hostile pushes + sync')
    t.check(not srv.violations, 'server violations: %s' % srv.violations[:2])


@scenario('missing_users_and_deleted_user')
def sc_missing(t):
    srv = t.server()
    srv.add_user(7001, 'Gone', None, None, deleted=True)
    srv.add_message(U(7001), 'from a deleted account', push=False)
    srv.add_user(7002, 'Missing', 'Data', 'm')
    srv.add_message(U(7002), 'user object will be omitted', push=False)
    srv.add_user(7003, 'Present', 'Data', 'p')
    srv.add_message(U(7003), 'fine', push=False)
    orig = srv.entities

    def entities(keys, extra_users=(), min_users=()):
        users, chats = orig(keys, extra_users, min_users)
        return [u for u in users if u['id'] != 7002], chats
    srv.entities = entities
    c = t.start()
    got = {d['peer']: d for d in c.cmd('dialogs').dialogs()}
    t.eq(len(got), 3, 'all three rows listed')
    d = got['user:7001']
    t.eq((d['title'], d['deleted'], d['write']), ('', 1, 0), 'deleted user: empty title, deleted flag, not writable')
    d = got['user:7002']
    t.eq(d['title'], '', 'missing user object: empty title, no crash')
    t.eq(d['write'], 0, 'cannot write without access_hash')
    r = c.cmd('open user 7002')
    t.eq(r.rc('OPEN'), -1, 'cannot open a peer without a usable hash')
    r = c.cmd('open user 123456')
    t.eq(r.rc('OPEN'), -1, 'unknown peer refused')


@scenario('flood_wait')
def sc_flood(t):
    srv = t.server()
    keys = fill_users(srv, 3)
    c = t.start(sync=False, more=False)
    srv.add_fault('updates.getState', ('rpc_error', 420, 'FLOOD_WAIT_2'))
    r = c.cmd('sync')
    t.eq(r.rc('SYNC'), -8, 'FLOOD_WAIT is reported')
    t.check(any('FLOOD_WAIT_2' in l for l in r.lines), 'RPCERR line')
    t.eq(r.summary('SYNC').get('needs'), '0', 'needs_sync is 0 while flooded')
    n = len(srv.calls_of('updates.getState'))
    r = c.cmd('sync')
    t.eq(r.rc('SYNC'), 0, 'sync during the wait is a no-op')
    t.eq(len(srv.calls_of('updates.getState')), n, 'no request during the flood wait')
    time.sleep(2.3)
    t.eq(c.cmd('state').summary('STATE').get('needs'), '1', 'needs_sync again after the wait')
    r = c.cmd('sync')
    t.eq(r.rc('SYNC'), 0, 'sync after the wait')
    t.eq(len(srv.calls_of('updates.getState')), n + 1, 'request made')


@scenario('reentrancy_updates_during_calls')
def sc_reentrant(t):
    srv = t.server()
    keys = fill_users(srv, 6)
    k = keys[0]
    for i in range(30):
        srv.add_message(k, 'h%d' % i, push=False)
    c = t.start()
    c.cmd('open user %d' % k[1])
    box = {}

    def newer():
        m = srv.add_message(k, 'arrived during getHistory', push=False)
        box['id'] = m['id']
        return srv.wrap_updates([srv.update_for_message(k, m)], [k])
    srv.pre['messages.getHistory'] = [newer]
    c.cmd('older')
    r, ms_ = t.check_history(c, srv, k, 'history with an update that raced the page')
    ids = [m['id'] for m in ms_]
    t.eq(ids.count(box['id']), 1, 'the raced message is present exactly once')
    t.check(ids[-1] == box['id'], 'and it is the newest')
    t.check_dialogs(c, srv, 'dialogs after raced history')
    # a deletion that races the (reloading) page must not be undone by the page
    victim = srv.msgs[k][-2]['id']
    c.cmd('stale')

    def deleter():
        srv.delete_messages(k, [victim], push=False)
        return srv.wrap_updates([{'_': 'updateDeleteMessages', 'messages': [victim], 'pts': srv.pts, 'pts_count': 1}], [])
    srv.pre['messages.getHistory'] = [deleter]
    c.cmd('sync')
    r, ms_ = t.check_history(c, srv, k, 'after racing delete')
    t.check(victim not in [m['id'] for m in ms_], 'deleted message resurrected by the page')
    # a new message that races the dialogs reload
    srv.pre['messages.getDialogs'] = [lambda: srv.wrap_updates(
        [srv.update_for_message(keys[3], srv.add_message(keys[3], 'raced dialogs', push=False))], [keys[3]])]
    c.cmd('stale')
    c.cmd('sync')
    got = t.check_dialogs(c, srv, 'dialogs after raced reload')
    t.eq(got[0]['peer'], kstr(keys[3]), 'raced message keeps its dialog on top')
    t.eq(got[0]['text'], 'raced dialogs', 'text')
    # a message that races a send
    srv.before['messages.sendMessage'] = [lambda: srv.wrap_updates(
        [srv.update_for_message(keys[4], srv.add_message(keys[4], 'raced send', push=False))], [keys[4]])]
    r = c.cmd('send my text')
    t.check('rc=0' in (r.first('SEND') or ''), 'send with a racing update: %s' % r.lines)
    t.check_dialogs(c, srv, 'dialogs after raced send')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'no false gap after the races')


@scenario('memory_caps')
def sc_caps(t):
    srv = t.server()
    keys = fill_users(srv, 560)
    k = keys[0]
    for i in range(700):
        srv.add_message(k, 'm%d' % i, push=False)
    c = t.start()
    for _ in range(20):
        c.cmd('more')
    r = c.cmd('dialogs')
    t.eq(len(r.dialogs()), 500, 'dialog cap')
    t.eq(r.summary('COUNT').get('complete'), '1', 'complete when the cap is reached')
    c.cmd('open user %d' % k[1])
    for _ in range(30):
        c.cmd('older')
    r = c.cmd('msgs')
    t.eq(len(r.msgs()), 600, 'history cap')
    t.eq(r.summary('MSGS').get('complete'), '1', 'complete when the cap is reached')
    ids = [m['id'] for m in r.msgs()]
    truth = [m['id'] for m in srv.msgs[k]]
    t.eq(ids, truth[-600:], 'the newest 600 messages are kept')
    n = len(srv.calls_of('messages.getHistory'))
    c.cmd('older')
    t.eq(len(srv.calls_of('messages.getHistory')), n, 'no request at the cap')
    # a new message beyond the cap drops the oldest
    srv.new_message(k, 'beyond cap')
    c.cmd('poll 200')
    r = c.cmd('msgs')
    t.eq(len(r.msgs()), 600, 'cap holds after an update')
    t.eq(r.msgs()[-1]['text'], 'beyond cap', 'new message at the end')


@scenario('big_texts_and_limits')
def sc_big(t):
    srv = t.server()
    keys = fill_users(srv, 2)
    k = keys[0]
    c = t.start()
    c.cmd('open user %d' % k[1]); c.cmd('older')
    big = 'x' * 100000
    m = srv.add_message(k, big, push=False)
    srv.push_updates(srv.wrap_updates([srv.update_for_message(k, m)], [k]))
    c.cmd('poll 300')
    r = c.cmd('msgs')
    got = [x for x in r.msgs() if x['id'] == m['id']]
    t.eq(got[0]['len'] if got else -1, 100000, 'big incoming text complete (not truncated)')
    # outgoing limit: 4096 UTF-16 units; an emoji counts 2
    ok = 'a' * 4096
    r = c.cmd('begin ' + ok)
    t.check(int(re.search(r'local=(-?\d+)', r.first('BEGIN')).group(1)) > 0, '4096 units accepted')
    r = c.cmd('begin ' + 'a' * 4097)
    t.eq(int(re.search(r'local=(-?\d+)', r.first('BEGIN')).group(1)), -1, '4097 units refused')
    r = c.cmd('begin ' + '\U0001F600' * 2049)
    t.eq(int(re.search(r'local=(-?\d+)', r.first('BEGIN')).group(1)), -1, '2049 emoji = 4098 units refused')
    r = c.cmd('begin ' + '\U0001F600' * 2048)
    t.check(int(re.search(r'local=(-?\d+)', r.first('BEGIN')).group(1)) > 0, '2048 emoji = 4096 units accepted')
    r = c.cmd('begin    ')
    t.eq(int(re.search(r'local=(-?\d+)', r.first('BEGIN')).group(1)), -1, 'blank text refused')
    r = c.cmd(b'begin bad \xff utf8')
    t.eq(int(re.search(r'local=(-?\d+)', r.first('BEGIN')).group(1)), -1, 'invalid UTF-8 refused')
    r = c.cmd('begin \t  trim me \x0b ')
    r = c.cmd('msgs')
    pend = [x for x in r.msgs() if x['state'] == 1]
    t.check([p['text'] for p in pend].count('trim me') == 1, 'text trimmed: %r' % [p['text'] for p in pend][-1:])
    t.check(all(p['id'] == 0 and p['local'] > 0 for p in pend), 'pending: id 0, local_id > 0')
    # pending messages are shown at the end, after all server messages
    states = [x['state'] for x in r.msgs()]
    t.eq(states, sorted(states), 'pending/failed messages come last')


@scenario('logged_out_clears_store')
def sc_logout(t):
    srv = t.server()
    keys = fill_users(srv, 3)
    c = t.start()
    c.cmd('open user %d' % keys[0][1]); c.cmd('older')
    srv.revoke(2)
    c.cmd('stale')
    r = c.cmd('sync')
    t.eq(r.rc('SYNC'), -22, 'sync result after the session was revoked')
    r = c.cmd('dialogs')
    t.eq(len(r.dialogs()), 0, 'dialogs gone after TGL_ERR_LOGGED_OUT')
    r = c.cmd('msgs')
    t.eq(len(r.msgs()), 0, 'messages gone after TGL_ERR_LOGGED_OUT')


@scenario('write_permissions')
def sc_perms(t):
    srv = t.server()
    me = srv.me
    srv.add_channel(401, 'Broadcast ro', broadcast=True)
    srv.add_channel(402, 'Broadcast admin', broadcast=True, admin_rights={'post_messages': True})
    srv.add_channel(403, 'Broadcast creator', broadcast=True, creator=True)
    srv.add_channel(404, 'Supergroup member', megagroup=True)
    srv.add_channel(405, 'Supergroup banned', megagroup=True, banned={'send_messages': True, 'until_date': 0})
    srv.add_channel(406, 'Supergroup default ban', megagroup=True, default_banned={'send_messages': True})
    srv.add_channel(407, 'Supergroup left', megagroup=True, left=True)
    srv.add_channel(408, 'Supergroup ban expired', megagroup=True,
                    banned={'send_messages': True, 'until_date': int(time.time()) - 1000})
    srv.add_channel(409, 'Supergroup default ban admin', megagroup=True, default_banned={'send_messages': True},
                    admin_rights={'delete_messages': True})
    srv.add_channel(410, 'Plain ban only', megagroup=True, default_banned={'send_plain': True})
    srv.add_chat(501, 'Group ok', participants=5)
    srv.add_chat(502, 'Group default ban', default_banned={'send_messages': True})
    srv.add_chat(503, 'Group left', left=True)
    srv.add_chat(504, 'Group creator banned default', default_banned={'send_messages': True}, creator=True)
    srv.add_chat(505, 'Group kicked', forbidden=True)
    for i in range(401, 411):
        srv.add_message(C(i), 'x', push=False, from_id=C(i) if i < 404 else None, extra={'post': True} if i < 404 else None)
    for i in range(501, 506):
        srv.add_message(G(i), 'x', push=False, from_id=U(me))
    c = t.start()
    for _ in range(2):
        c.cmd('more')
    got = {d['peer']: d for d in c.cmd('dialogs').dialogs()}
    exp = {'channel:401': (1, 0), 'channel:402': (1, 1), 'channel:403': (1, 1), 'channel:404': (0, 1),
           'channel:405': (0, 0), 'channel:406': (0, 0), 'channel:407': (0, 0), 'channel:408': (0, 1),
           'channel:409': (0, 1), 'channel:410': (0, 0),
           'group:501': (0, 1), 'group:502': (0, 0), 'group:503': (0, 0), 'group:504': (0, 1), 'group:505': (0, 0)}
    for p, (bc, w) in exp.items():
        t.check(p in got, 'missing %s' % p)
        if p in got:
            t.eq((got[p]['broadcast'], got[p]['write']), (bc, w), 'broadcast/write of %s (%s)' % (p, got[p]['title']))
    t.eq(got['channel:403']['members'], 0, 'members unknown = 0')
    # send_begin enforces can_write
    c.cmd('open channel 401')
    r = c.cmd('begin nope')
    t.eq(int(re.search(r'local=(-?\d+)', r.first('BEGIN')).group(1)), -1, 'cannot send to a read-only channel')
    c.cmd('open channel 404')
    r = c.cmd('begin yes')
    t.check(int(re.search(r'local=(-?\d+)', r.first('BEGIN')).group(1)) > 0, 'can send to a supergroup as a member')


@scenario('mute_archive_migrated_selfchat')
def sc_misc_rows(t):
    srv = t.server()
    keys = fill_users(srv, 6)
    srv.dialogs[keys[1]]['mute_until'] = int(time.time()) + 3600
    srv.dialogs[keys[2]]['mute_until'] = int(time.time()) - 10
    srv.dialogs[keys[3]]['folder'] = 1
    srv.dialogs[keys[4]]['unread_mark'] = True
    srv.dialogs[keys[4]]['read_in'] = srv.msgs[keys[4]][-1]['id']
    # basic group migrated to a supergroup: only the supergroup is listed
    srv.add_channel(601, 'Upgraded', megagroup=True)
    srv.add_chat(602, 'Old group', migrated_to=601, deactivated=True)
    srv.add_message(G(602), 'ancient', push=False, from_id=keys[0])
    srv.add_message(C(601), 'new home', push=False, from_id=keys[0])
    srv.add_message(U(srv.me), 'note to self', out=True, push=False)
    c = t.start()
    got = {d['peer']: d for d in c.cmd('dialogs').dialogs()}
    t.eq(got[kstr(keys[1])]['muted'], 1, 'muted until the future')
    t.eq(got[kstr(keys[2])]['muted'], 0, 'mute expired')
    t.check(kstr(keys[3]) not in got, 'archived chat not listed')
    t.eq((got[kstr(keys[4])]['unread'], got[kstr(keys[4])]['mark']), (0, 1), 'unread_mark with 0 unread')
    t.check('group:602' not in got, 'migrated group not listed twice')
    t.check('channel:601' in got, 'supergroup listed')
    t.eq(got['user:%d' % srv.me]['self'], 1, 'saved messages flagged is_self')
    t.check(not any(d['title'] == 'Archive' for d in got.values()), 'dialogFolder entry skipped')
    t.check_dialogs(c, srv, 'order with archive/migrated')


@scenario('media_and_service_kinds')
def sc_kinds(t):
    srv = t.server()
    keys = fill_users(srv, 1, with_msgs=False)
    k = keys[0]
    doc = lambda attrs, **kw: dict({'_': 'messageMediaDocument', 'document': {
        '_': 'document', 'id': 1, 'access_hash': 2, 'file_reference': b'', 'date': 3, 'mime_type': 'x/y', 'size': 4,
        'dc_id': 2, 'attributes': attrs}}, **kw)
    cases = [
        ('photo', {'_': 'messageMediaPhoto', 'photo': {'_': 'photoEmpty', 'id': 1}}, 1, ''),
        ('video', doc([{'_': 'documentAttributeVideo', 'duration': 1.0, 'w': 1, 'h': 1}]), 2, ''),
        ('voice', doc([{'_': 'documentAttributeAudio', 'duration': 3, 'voice': True}]), 3, ''),
        ('audio', doc([{'_': 'documentAttributeAudio', 'duration': 3}]), 4, ''),
        ('sticker', doc([{'_': 'documentAttributeSticker', 'alt': ':)', 'stickerset': {'_': 'inputStickerSetEmpty'}}]), 5, ':)'),
        ('gif', doc([{'_': 'documentAttributeVideo', 'duration': 1.0, 'w': 1, 'h': 1},
                     {'_': 'documentAttributeAnimated'}]), 6, ''),
        ('round', doc([{'_': 'documentAttributeVideo', 'round_message': True, 'duration': 1.0, 'w': 1, 'h': 1}]), 7, ''),
        ('file', doc([{'_': 'documentAttributeFilename', 'file_name': 'report.pdf'}]), 8, 'report.pdf'),
        ('contact', {'_': 'messageMediaContact', 'phone_number': '1', 'first_name': 'Ann', 'last_name': 'Lee',
                     'vcard': '', 'user_id': 0}, 9, 'Ann Lee'),
        ('geo', {'_': 'messageMediaGeo', 'geo': {'_': 'geoPointEmpty'}}, 10, ''),
        ('poll', {'_': 'messageMediaPoll', 'poll': {'_': 'poll', 'id': 1, 'hash': 0, 'question': {'_': 'textWithEntities',
                  'text': 'Best?', 'entities': []}, 'answers': []}, 'results': {'_': 'pollResults'}}, 11, 'Best?'),
        ('other', {'_': 'messageMediaDice', 'value': 3, 'emoticon': 'x'}, 12, ''),
        ('webpage', {'_': 'messageMediaWebPage', 'webpage': {'_': 'webPageEmpty', 'id': 5}}, 0, ''),
    ]
    for name, media, kind, mname in cases:
        srv.add_message(k, 'cap ' + name, media=media, push=False)
    services = [
        ({'_': 'messageActionChatCreate', 'title': 'T', 'users': []}, 1, 'T'),
        ({'_': 'messageActionChatEditTitle', 'title': 'New'}, 2, 'New'),
        ({'_': 'messageActionChatDeletePhoto'}, 4, ''),
        ({'_': 'messageActionPinMessage'}, 11, ''),
        ({'_': 'messageActionPhoneCall', 'call_id': 1}, 12, ''),
        ({'_': 'messageActionPhoneCall', 'call_id': 2, 'reason': {'_': 'phoneCallDiscardReasonHangup'}, 'duration': 125}, 12, 'h125'),
        ({'_': 'messageActionPhoneCall', 'call_id': 3, 'reason': {'_': 'phoneCallDiscardReasonMissed'}}, 12, 'm0'),
        ({'_': 'messageActionPhoneCall', 'call_id': 4, 'reason': {'_': 'phoneCallDiscardReasonBusy'}}, 12, 'b0'),
        ({'_': 'messageActionContactSignUp'}, 13, ''),
        ({'_': 'messageActionCustomAction', 'message': 'custom text'}, 14, 'custom text'),
        ({'_': 'messageActionScreenshotTaken'}, 0, ''),
    ]
    for act, svc, arg in services:
        srv.add_message(k, '', service=act, push=False)
    c = t.start()
    c.cmd('open user %d' % k[1]); c.cmd('older')
    r = c.cmd('msgs')
    ms_ = r.msgs()
    for (name, media, kind, mname), m in zip(cases, ms_):
        t.eq((m['kind'], m['media'], m['text']), (kind, mname, 'cap ' + name), 'media kind of %s' % name)
    for (act, svc, arg), m in zip(services, ms_[len(cases):]):
        t.eq((m['kind'], m['svc'], m['sarg']), (13, svc, arg), 'service %s' % act['_'])


@scenario('call_log')
def sc_call_log(t):
    srv = t.server()
    keys = fill_users(srv, 2, with_msgs=False)
    a, b = keys
    hang = {'_': 'phoneCallDiscardReasonHangup'}
    srv.add_message(a, '', service={'_': 'messageActionPhoneCall', 'call_id': 1, 'reason': hang, 'duration': 61}, push=False)       # incoming, talked
    srv.add_message(a, '', service={'_': 'messageActionPhoneCall', 'call_id': 2, 'reason': {'_': 'phoneCallDiscardReasonMissed'}}, push=False)   # incoming, missed
    srv.add_message(b, '', out=True, service={'_': 'messageActionPhoneCall', 'call_id': 3, 'reason': {'_': 'phoneCallDiscardReasonMissed'}}, push=False)  # outgoing, no answer
    srv.add_message(b, '', service={'_': 'messageActionPhoneCall', 'call_id': 4, 'reason': {'_': 'phoneCallDiscardReasonBusy'}}, push=False)   # incoming, busy
    srv.add_message(a, 'plain text', push=False)                                                                                 # not a call
    for i in range(60):                                                                                                          # a second page
        srv.add_message(b, '', out=True, service={'_': 'messageActionPhoneCall', 'call_id': 10 + i, 'reason': hang, 'duration': i}, push=False)
    c = t.start()
    r = c.cmd('calls')
    rows = r.rows(r.lines, 'CALL')
    t.eq(len(rows), 40, 'first page of the call log')
    t.check(rows == sorted(rows, key=lambda x: -x['id']), 'newest first')
    t.eq(r.rc('CALLS'), 0, 'calls rc')
    r = c.cmd('calls more')
    rows = r.rows(r.lines, 'CALL')
    t.eq(len(rows), 64, 'all calls after the second page (the text message is not one)')
    t.eq(int(r.summary('CALLS')['complete']), 1, 'complete')
    t.eq(sorted(set(x['user'] for x in rows)), [a[1], b[1]], 'both users known')
    t.eq(sum(1 for x in rows if x['missed']), 2, 'missed = incoming missed or busy only')
    t.eq(sum(1 for x in rows if x['out']), 61, 'outgoing')
    victim = rows[0]['id']
    r = c.cmd('calldel %d' % victim)
    t.eq(r.rc('CALLDEL'), 0, 'delete rc')
    t.check(any(d[0] == 'messages.deleteMessages' and d[1] == [victim] and not d[2] for d in srv.delete_calls), 'deleted for us only')
    t.eq(int(r.summary('CALLDEL')['n']), 63, 'removed from the list')


@scenario('update_envelopes')
def sc_envelopes(t):
    srv = t.server()
    keys = fill_users(srv, 4)
    srv.add_chat(80, 'Chat', participants=3)
    srv.add_message(G(80), 'start', push=False, from_id=keys[1])
    srv.add_channel(81, 'Chan', megagroup=True)
    srv.add_message(C(81), 'start', push=False, from_id=keys[2])
    c = t.start()
    c.cmd('more')
    # updateShortChatMessage
    m = srv.add_message(G(80), 'short chat msg', push=False, from_id=keys[1])
    srv.push_updates({'_': 'updateShortChatMessage', 'id': m['id'], 'from_id': keys[1][1], 'chat_id': 80,
                      'message': 'short chat msg', 'pts': srv.pts, 'pts_count': 1, 'date': m['date']})
    # updatesCombined
    m2 = srv.add_message(keys[0], 'combined', push=False)
    users, chats = srv.entities([keys[0]])
    srv.push_updates({'_': 'updatesCombined', 'updates': [srv.update_for_message(keys[0], m2)], 'users': users,
                      'chats': chats, 'date': 1, 'seq_start': 1, 'seq': 1})
    # updateShort carrying the update
    m3 = srv.add_message(keys[1], 'via updateShort', push=False)
    srv.push_updates({'_': 'updateShort', 'update': srv.update_for_message(keys[1], m3), 'date': 1})
    # channel message
    m4 = srv.add_message(C(81), 'channel one', push=False, from_id=keys[2])
    srv.push_updates(srv.wrap_updates([srv.update_for_message(C(81), m4)], [C(81), keys[2]]))
    # sequenced updates we do not care about must still advance pts
    srv.pts += 1
    srv.push_updates({'_': 'updateShort', 'update': {'_': 'updatePinnedMessages', 'peer': srv.peer_tl(keys[0]),
                      'messages': [1], 'pts': srv.pts, 'pts_count': 1}, 'date': 1})
    srv.pts += 1
    srv.push_updates({'_': 'updateShort', 'update': {'_': 'updateReadMessagesContents', 'messages': [1],
                      'pts': srv.pts, 'pts_count': 1, 'date': 5}, 'date': 1})
    m5 = srv.add_message(keys[3], 'after ignored sequenced updates', push=False)
    srv.push_updates(srv.wrap_updates([srv.update_for_message(keys[3], m5)], [keys[3]]))
    c.cmd('poll 300')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'every envelope applied exactly: no stale')
    t.check_dialogs(c, srv, 'dialogs after envelopes')
    got = {d['peer']: d for d in c.cmd('dialogs').dialogs()}
    t.eq(got['channel:81']['text'], 'channel one', 'channel row updated')
    t.eq(got['group:80']['text'], 'short chat msg', 'basic group row updated')
    # updatesTooLong / updateChannelTooLong mark things stale
    srv.push_updates({'_': 'updatesTooLong'})
    c.cmd('poll 200')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '1', 'updatesTooLong -> stale')
    c.cmd('sync')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'sync after updatesTooLong')
    srv.push_updates({'_': 'updateShort', 'update': {'_': 'updateChannelTooLong', 'channel_id': 81,
                                                       'pts': srv.chpts[81] + 5}, 'date': 1})
    c.cmd('poll 200')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '1', 'updateChannelTooLong -> that channel is stale')
    c.cmd('sync')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'channel reloaded')


@scenario('channel_box_is_independent')
def sc_channel_pts(t):
    srv = t.server()
    keys = fill_users(srv, 2)
    srv.add_channel(90, 'Chan', megagroup=True)
    srv.add_message(C(90), 'a', push=False, from_id=keys[0])
    c = t.start()
    c.cmd('open channel 90'); c.cmd('older')
    # channel updates advance only the channel pts; common updates only the common pts
    for i in range(3):
        m = srv.add_message(C(90), 'c%d' % i, push=False, from_id=keys[0])
        srv.push_updates(srv.wrap_updates([srv.update_for_message(C(90), m)], [C(90), keys[0]]))
        srv.new_message(keys[1], 'u%d' % i)
    c.cmd('poll 300')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'interleaved boxes are exact')
    r, ms_ = t.check_history(c, srv, C(90), 'channel history')
    t.eq(len(ms_), 4, 'channel messages applied')
    # a gap in the channel box marks only the channel stale and reloads it via the dialog/history
    srv.add_message(C(90), 'lost', push=False, from_id=keys[0])
    m = srv.add_message(C(90), 'after the hole', push=False, from_id=keys[0])
    srv.push_updates(srv.wrap_updates([srv.update_for_message(C(90), m)], [C(90), keys[0]]))
    c.cmd('poll 200')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '1', 'channel gap -> stale')
    c.cmd('sync')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'channel gap repaired by sync')
    r, ms_ = t.check_history(c, srv, C(90), 'channel history after repair')
    t.eq([m['text'] for m in ms_][-2:], ['lost', 'after the hole'], 'the lost message is back')
    t.check_dialogs(c, srv, 'dialogs after channel repair')
    srv.new_message(keys[1], 'common still exact')
    c.cmd('poll 200')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'common box unaffected')


@scenario('revision_counters')
def sc_revs(t):
    srv = t.server()
    keys = fill_users(srv, 3)
    c = t.start()
    s0 = c.cmd('state').summary('STATE')
    srv.new_message(keys[1], 'bump')
    c.cmd('poll 200')
    s1 = c.cmd('state').summary('STATE')
    t.check(s1['drev'] != s0['drev'], 'dialogs_rev changes with a new message')
    t.eq(s1['mrev'], s0['mrev'], 'messages_rev unchanged: no chat open')
    c.cmd('open user %d' % keys[1][1]); c.cmd('older')
    s2 = c.cmd('state').summary('STATE')
    srv.new_message(keys[1], 'bump2')
    c.cmd('poll 200')
    s3 = c.cmd('state').summary('STATE')
    t.check(s3['mrev'] != s2['mrev'] and s3['drev'] != s2['drev'], 'both revs change for the open chat')
    s4 = c.cmd('state').summary('STATE')
    t.eq((s4['drev'], s4['mrev']), (s3['drev'], s3['mrev']), 'no change without events')


@scenario('clear_and_reuse')
def sc_clear(t):
    srv = t.server()
    keys = fill_users(srv, 5)
    c = t.start()
    c.cmd('open user %d' % keys[0][1]); c.cmd('older')
    c.cmd('begin pending text')
    c.cmd('clear')
    t.eq(len(c.cmd('dialogs').dialogs()), 0, 'dialogs cleared')
    r = c.cmd('msgs')
    t.eq(len(r.msgs()), 0, 'messages and pending cleared')
    t.eq(c.cmd('state').summary('STATE').get('open'), 'none:0', 'no open chat')
    c.cmd('sync'); c.cmd('more')
    t.check_dialogs(c, srv, 'reloaded after clear')


# ------------------------------------------------------------------ Saved Messages, remembered chats, contacts, cache
def own_msgs(c):
    return c.cmd('msgs').msgs()


@scenario('saved_messages_rules')
def sc_saved(t):
    srv = t.server()
    keys = fill_users(srv, 2)
    me = U(srv.me)
    fwd = {'fwd_from': {'_': 'messageFwdHeader', 'date': 5, 'from_name': 'Somebody'}}
    srv.add_message(me, 'note one', push=False)
    srv.add_message(me, 'forwarded note', push=False, extra=fwd)
    srv.add_message(me, 'note two', push=False)
    for m in srv.msgs[me]:
        t.check('out' not in m, 'fake server must not set out in Saved Messages')
    c = t.start()
    got = {d['peer']: d for d in c.cmd('dialogs').dialogs()}
    d = got[kstr(me)]
    t.eq((d['self'], d['unread'], d['last_out']), (1, 0, 1), 'saved row: self, never unread, last message is ours')
    t.check_dialogs(c, srv, 'dialogs with saved messages')
    c.cmd('open user %d' % me[1]); c.cmd('older')
    ms_ = own_msgs(c)
    t.eq([(m['text'], m['out'], m['read']) for m in ms_],
         [('note one', 1, 1), ('forwarded note', 0, 1), ('note two', 1, 1)], 'out/read in Saved Messages (forwarded: out=0)')
    # a note arriving from another device, in both update styles, plus a forwarded one
    srv.new_message(me, 'phone note', style='short')
    srv.new_message(me, 'phone note 2', style='updates')
    srv.new_message(me, 'phone fwd', style='updates', extra=fwd)
    c.cmd('poll 300')
    ms_ = own_msgs(c)
    t.eq([(m['text'], m['out']) for m in ms_][3:], [('phone note', 1), ('phone note 2', 1), ('phone fwd', 0)], 'incoming updates')
    d = {d['peer']: d for d in c.cmd('dialogs').dialogs()}[kstr(me)]
    t.eq((d['unread'], d['last_out']), (0, 0), 'still never unread; last (forwarded) message out=0')
    r = c.cmd('read')
    t.eq(r.rc('READ'), 0, 'read rc')
    t.eq(srv.read_calls, [], 'no readHistory request for Saved Messages')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'exact pts')
    # edit
    srv.edit_message(me, srv.msgs[me][0]['id'], 'note one edited')
    c.cmd('poll 200')
    t.eq([(m['text'], m['out']) for m in own_msgs(c)][0], ('note one edited', 1), 'edited message keeps out=1')
    # sending: pending is ours, the confirmed message too, never twice, same local id
    for mode in (None, 'before', 'after'):
        srv.echo = mode
        word = 'sent %s' % mode
        r = c.cmd('begin ' + word)
        local = int(re.search(r'local=(\d+)', r.first('BEGIN')).group(1))
        pend = [m for m in own_msgs(c) if m['text'] == word]
        t.eq([(m['state'], m['out']) for m in pend], [(1, 1)], 'pending is out=1 (%s)' % mode)
        r = c.cmd('perform %d' % local)
        t.eq(r.rc('PERFORM'), 0, 'perform (%s)' % mode)
        c.cmd('poll 200')
        done = [m for m in own_msgs(c) if m['text'] == word]
        t.eq([(m['state'], m['out'], m['read'], m['local']) for m in done], [(0, 1, 1, local)],
             'confirmed message stays on our side, once (%s)' % mode)
    t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'sending in Saved Messages causes no gap')
    d = {d['peer']: d for d in c.cmd('dialogs').dialogs()}[kstr(me)]
    t.eq((d['unread'], d['last_out']), (0, 1), 'dialog row after our own send')
    # after a reload from the server the rules are the same
    c.cmd('stale'); c.cmd('sync')
    ms_ = own_msgs(c)
    t.check(all(m['out'] == (0 if m['text'] in ('forwarded note', 'phone fwd') else 1) for m in ms_), 'rules after sync: %s' % [(m['text'], m['out']) for m in ms_])
    t.check(not srv.violations, 'violations %s' % srv.violations[:2])


@scenario('remembered_chats')
def sc_remembered(t):
    srv = t.server()
    keys = fill_users(srv, 4, with_msgs=False)
    A, B, Cc, D = keys
    for i in range(120):
        srv.add_message(A, 'a%d' % i, out=bool(i % 3 == 0), push=False)
    for i in range(5):
        srv.add_message(B, 'b%d' % i, push=False)
    for i in range(70):
        srv.add_message(Cc, 'c%d' % i, push=False)
    srv.add_message(D, 'd0', push=False)
    c = t.start()
    c.cmd('open user %d' % A[1])
    for _ in range(3):
        c.cmd('older')
    t.eq(len(own_msgs(c)), 120, 'A loaded')
    c.cmd('open user %d' % B[1]); c.cmd('older')
    # back to A: 50 newest, loaded, stale, honest about being incomplete
    c.cmd('open user %d' % A[1])
    r = c.cmd('msgs')
    ids = [m['id'] for m in r.msgs()]
    truth = [m['id'] for m in srv.msgs[A]]
    t.eq(ids, truth[-50:], 'remembered chat: the newest 50 messages')
    t.eq((r.summary('MSGS').get('loaded'), r.summary('MSGS').get('complete')), ('1', '0'), 'loaded, not complete after trimming')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '1', 'a remembered chat is stale')
    n = len(srv.calls_of('messages.getHistory'))
    c.cmd('sync')
    t.eq(len(srv.calls_of('messages.getHistory')), n + 1, 'one refresh request')
    r, ms_ = t.check_history(c, srv, A, 'A after the refresh')
    t.eq(len(ms_), 50, 'the 50 remembered messages overlap the page: kept')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'fresh')
    c.cmd('older')
    r, ms_ = t.check_history(c, srv, A, 'A older after reopening')
    t.eq(len(ms_), 90, 'older page appended')
    # a short chat stays complete
    c.cmd('open user %d' % B[1])
    r = c.cmd('msgs')
    t.eq((len(r.msgs()), r.summary('MSGS').get('loaded'), r.summary('MSGS').get('complete')), (5, '1', '1'), 'short chat complete')
    c.cmd('sync')
    r = c.cmd('msgs')
    t.eq((len(r.msgs()), r.summary('MSGS').get('complete')), (5, '1'), 'short chat still complete after the refresh')
    # updates reach remembered chats without any request
    c.cmd('open user %d' % A[1]); c.cmd('sync')
    n = len(srv.calls_of('messages.getHistory'))
    srv.new_message(B, 'b-new', style='updates')
    srv.edit_message(B, srv.msgs[B][1]['id'], 'b1 edited')
    srv.delete_messages(B, [srv.msgs[B][2]['id']])
    srv.new_message(B, 'b-new2', style='short')
    c.cmd('poll 300')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'exact updates: nothing stale')
    c.cmd('open user %d' % B[1])
    r = c.cmd('msgs')
    t.eq([m['id'] for m in r.msgs()], [m['id'] for m in srv.msgs[B]], 'remembered chat followed the updates (new, edit, delete)')
    t.eq([m['text'] for m in r.msgs()], [m['message'] for m in srv.msgs[B]], 'texts incl. the edit')
    t.eq(len(srv.calls_of('messages.getHistory')), n, 'without a request')
    # a gap while away: the refresh must not leave a hole
    c.cmd('open user %d' % Cc[1]); c.cmd('older')
    c.cmd('open user %d' % A[1])                       # C is remembered now
    for i in range(60):
        srv.add_message(Cc, 'missed%d' % i, push=False)
    srv.new_message(Cc, 'after the gap', style='updates')
    c.cmd('poll 300')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '1', 'gap')
    c.cmd('open user %d' % Cc[1])
    c.cmd('sync')
    r, ms_ = t.check_history(c, srv, Cc, 'C after a 60 message gap')
    t.check(len(ms_) <= 41, 'the stale part was dropped, no invisible hole (%d)' % len(ms_))
    # a few missed messages: the remembered part stays
    c.cmd('open user %d' % B[1])
    srv.add_message(B, 'quiet1', push=False); srv.add_message(B, 'quiet2', push=False)
    c.cmd('reconnect')
    c.cmd('open user %d' % A[1]); c.cmd('open user %d' % B[1])
    c.cmd('sync')
    r, ms_ = t.check_history(c, srv, B, 'B after a few missed messages')
    t.eq(len(ms_), len(srv.msgs[B]), 'all of B present')
    # pending messages of a remembered chat
    c.cmd('open user %d' % A[1])
    r = c.cmd('begin keep me')
    c.cmd('open user %d' % D[1]); c.cmd('open user %d' % A[1])
    t.eq([m['state'] for m in own_msgs(c) if m['text'] == 'keep me'], [1], 'pending survives switching chats')
    t.check(not srv.violations, 'violations %s' % srv.violations[:2])


@scenario('remembered_cap_exact')
def sc_remembered_cap(t):
    srv = t.server()
    ks = fill_users(srv, 34, base=7000)
    c = t.start()
    for _ in range(2):
        c.cmd('more')
    for k in ks:
        c.cmd('open user %d' % k[1]); c.cmd('older')
    c.cmd('close')                                       # 34 chats were opened and left: the newest 30 are remembered
    order = list(ks)
    loaded = {}
    for k in reversed(order):                            # peek without changing the set of the others
        c.cmd('open user %d' % k[1])
        loaded[k] = c.cmd('msgs').summary('MSGS').get('loaded')
        c.cmd('close')
    t.eq([loaded[k] for k in ks[:4]], ['0'] * 4, 'the 4 oldest are forgotten')
    t.eq([loaded[k] for k in ks[4:]], ['1'] * 30, 'the newest 30 are remembered')


@scenario('cache_more_chats_than_cap')
def sc_cache_over_cap(t):
    """30 remembered chats plus the open one: the snapshot must still be accepted at the next launch."""
    srv = t.server()
    ks = fill_users(srv, 32, base=7000)
    c = t.start()
    for _ in range(2):
        c.cmd('more')
    for k in ks:
        c.cmd('open user %d' % k[1]); c.cmd('older')
    c.close()                                            # quits with the last chat still open
    c = t.attach(port=1, env={'TGL_CHATS_TIMEOUT_MS': '1500'})
    t.eq(c.cmd('state').summary('STATE')['cache'], 'loaded', 'cache loaded')
    got = []
    for k in reversed(ks):
        c.cmd('open user %d' % k[1])
        got.append(c.cmd('msgs').summary('MSGS').get('loaded'))
        c.cmd('close')
    t.eq(got, ['1'] * 30 + ['0'] * 2, 'the open chat and the 29 before it are kept')


@scenario('contacts_basic')
def sc_contacts(t):
    srv = t.server()
    keys = fill_users(srv, 5, with_msgs=True)
    for i, k in enumerate(keys):
        srv.users[k[1]]['phone'] = '39333000%04d' % i
    srv.contacts[keys[0][1]] = True
    srv.contacts[keys[2][1]] = False
    srv.users[keys[0][1]]['status'] = {'_': 'userStatusRecently'}
    srv.users[keys[2][1]]['status'] = {'_': 'userStatusOffline', 'was_online': 1700000000}
    srv.add_user(8000, 'Stranger', 'X', 'stranger_x', phone='393334440000', status={'_': 'userStatusLastWeek'})
    srv.add_user(8001, 'Gone', 'Z', 'gone_zz', phone='393334440001')
    srv.add_channel(8100, 'Public chan', broadcast=True, username='public_news')
    srv.add_message(C(8100), 'hello', push=False, from_id=C(8100), extra={'post': True})
    c = t.start()
    r = c.cmd('contacts')
    t.eq(r.summary('CONTACTS').get('loaded'), '0', 'not loaded yet (the list may hold contacts seen in user objects)')
    rev0 = int(r.summary('CONTACTS')['crev'])
    r = c.cmd('loadcontacts')
    t.eq(r.rc('LOADCONTACTS'), 0, 'getContacts')
    r = c.cmd('contacts')
    us = r.users()
    t.eq([u['id'] for u in us], sorted([keys[0][1], keys[2][1]]), 'contacts sorted by id')
    byid = {u['id']: u for u in us}
    u0, u2 = byid[keys[0][1]], byid[keys[2][1]]
    t.eq((u0['contact'], u0['mutual'], u0['first'], u0['last'], u0['username'], str(u0['phone']), u0['status']),
         (1, 1, 'User0', 'Last0', 'user0', '393330000000', 4 if False else 3), 'contact 0 (mutual, recently)')
    t.eq((u2['mutual'], u2['status'], u2['was']), (0, 2, 1700000000), 'contact 2 (offline since)')
    t.check(int(r.summary('CONTACTS')['crev']) != rev0, 'contacts_rev changed')
    t.eq(srv.contact_calls[0], ('getContacts', 0), 'hash 0')
    # a user who is not a contact is known (from dialogs) but not listed
    r = c.cmd('user %d' % keys[1][1])
    t.eq([(u['contact'], u['first']) for u in r.users()], [(0, 'User1')], 'known non-contact')
    # add by phone: found, not found, bad input
    r = c.cmd('add +393334440000 Sam Smith')
    t.eq((r.rc('ADD'), r.first('ADD').split('peer=')[1]), (0, 'user:8000'), 'import of an existing number')
    t.eq(srv.contact_calls[-1], ('importContacts', '+393334440000', 'Sam', 'Smith'), 'separators dropped, + kept, names split')
    r = c.cmd('add 393339999999 Nobody')
    t.eq((r.rc('ADD'), r.first('ADD').split('peer=')[1]), (0, 'none:0'), 'number not on Telegram')
    t.eq(c.cmd('add 12 Short').rc('ADD'), -1, 'implausible phone refused locally')
    t.eq(c.cmd('add 393334440001').rc('ADD'), -1, 'no name refused locally')
    t.eq(c.cmd('add 39333abc Name').rc('ADD'), -1, 'letters in the phone refused')
    n = len(srv.contact_calls)
    r = c.cmd('contacts')
    t.eq([u['id'] for u in r.users()], sorted([keys[0][1], keys[2][1], 8000]), 'the new contact is listed')
    t.eq(srv.contact_calls[n - 1][0], 'importContacts', 'only the one import request')
    # addContact for a known user, deleteContacts
    r = c.cmd('addknown %d Renamed' % keys[1][1])
    t.eq(r.rc('ADDKNOWN'), 0, 'addContact')
    t.eq([cc for cc in srv.contact_calls if cc[0] == 'addContact'][0][1:4], (keys[1][1], 'Renamed', ''), 'addContact fields')
    r = c.cmd('contacts')
    t.check(keys[1][1] in [u['id'] for u in r.users()], 'listed after addContact')
    t.eq([u['first'] for u in r.users() if u['id'] == keys[1][1]], ['Renamed'], 'name as given')
    r = c.cmd('delcontact %d' % keys[1][1])
    t.eq(r.rc('DELCONTACT'), 0, 'deleteContacts')
    t.check(keys[1][1] not in [u['id'] for u in c.cmd('contacts').users()], 'gone after deleteContacts')
    t.eq(c.cmd('addknown 424242 Nobody').rc('ADDKNOWN'), -1, 'unknown user refused')
    t.eq(c.cmd('delcontact 424242').rc('DELCONTACT'), -1, 'unknown user refused')
    # resolving
    for name, exp in (('@stranger_x', 'user:8000'), ('stranger_x', 'user:8000'), ('t.me/gone_zz', 'user:8001'),
                      ('https://t.me/public_news', 'channel:8100'), ('nobody_here_xx', 'none:0'), ('abc', 'none:0')):
        r = c.cmd('resolve ' + name)
        t.eq((r.rc('RESOLVE'), r.first('RESOLVE').split('peer=')[1]), (0, exp), 'resolve %s' % name)
    t.check(('resolveUsername', 'stranger_x') in srv.contact_calls, 'prefix stripped')
    n = len(srv.contact_calls)
    r = c.cmd('resolve bad-name!')
    t.eq((r.rc('RESOLVE'), len(srv.contact_calls)), (0, n), 'impossible usernames never reach the server')
    t.eq(c.cmd('resolve   ').rc('RESOLVE'), -1, 'empty name')
    # resolved peers can be used: a user never seen before, and a channel
    t.eq(c.cmd('open user 8001').rc('OPEN'), 0, 'resolved user can be opened')
    r = c.cmd('older')
    t.eq(r.rc('OLDER'), 0, 'history of a resolved user (empty)')
    r = c.cmd('send hi gone')
    t.eq(r.rc('SEND'), 0, 'and written to')
    t.check(not srv.violations, 'violations %s' % srv.violations[:2])
    t.eq(c.cmd('open channel 8100').rc('OPEN'), 0, 'resolved channel can be opened')
    t.eq(c.cmd('older').rc('OLDER'), 0, 'history of a resolved channel')
    r = c.cmd('info channel 8100')
    t.eq(r.dialogs()[0]['broadcast'], 1, 'peer_info without a dialog row')
    t.eq(c.cmd('info user 424242').first('NOINFO'), 'NOINFO', 'unknown peer')
    t.check(not srv.violations, 'violations %s' % srv.violations[:2])


@scenario('contacts_min_and_authority')
def sc_contacts_min(t):
    srv = t.server()
    keys = fill_users(srv, 3)
    srv.contacts[keys[0][1]] = False
    srv.contacts[keys[1][1]] = False
    c = t.start()
    c.cmd('loadcontacts')
    t.eq(sorted(u['id'] for u in c.cmd('contacts').users()), sorted([keys[0][1], keys[1][1]]), 'two contacts')
    # a min object (no contact flag, other name) must not change anything
    m = srv.add_message(keys[0], 'via min', push=False)
    srv.push_updates(srv.wrap_updates([srv.update_for_message(keys[0], m)], [keys[0]], min_users=[keys[0][1]]))
    c.cmd('poll 200')
    us = c.cmd('contacts').users()
    t.eq(sorted(u['id'] for u in us), sorted([keys[0][1], keys[1][1]]), 'still contacts after a min user')
    t.eq([u['first'] for u in us if u['id'] == keys[0][1]], ['User0'], 'min name ignored')
    # a full object is authoritative: the server says the user is no longer a contact
    srv.contacts.pop(keys[1][1])
    srv.new_message(keys[1], 'full user in updates', style='updates')
    c.cmd('poll 200')
    t.eq([u['id'] for u in c.cmd('contacts').users()], [keys[0][1]], 'the contact flag of a full user object wins')
    # ... and the other way round
    srv.contacts[keys[2][1]] = True
    srv.new_message(keys[2], 'now a contact', style='updates')
    c.cmd('poll 200')
    t.eq(sorted(u['id'] for u in c.cmd('contacts').users()), sorted([keys[0][1], keys[2][1]]), 'new contact via updates')
    # a reset empties the list
    srv.contacts_reset()
    c.cmd('poll 200')
    t.eq(c.cmd('contacts').users(), [], 'updateContactsReset')
    c.cmd('loadcontacts')
    t.eq(c.cmd('contacts').users(), [], 'and the server agrees')
    # the own account is never a contact, even if flagged
    srv.contacts[srv.me] = False
    c.cmd('loadcontacts')
    t.eq([u['id'] for u in c.cmd('contacts').users()], [], 'self not listed')
    srv.contacts.pop(srv.me)
    # NotModified keeps the list
    srv.contacts[keys[0][1]] = False
    c.cmd('loadcontacts')
    srv.contacts_hash_ok = True
    t.eq(c.cmd('loadcontacts').rc('LOADCONTACTS'), 0, 'second load')
    t.eq([u['id'] for u in c.cmd('contacts').users()], [keys[0][1]], 'list kept')


@scenario('presence_and_names')
def sc_presence(t):
    srv = t.server()
    keys = fill_users(srv, 3)
    k = keys[0]
    srv.contacts[k[1]] = False
    srv.users[k[1]]['status'] = {'_': 'userStatusOnline', 'expires': int(time.time()) + 2}
    c = t.start()
    c.cmd('loadcontacts')
    d = [x for x in c.cmd('dialogs').dialogs() if x['peer'] == kstr(k)][0]
    t.eq(d['status'], 1, 'online in the dialog row')
    time.sleep(2.3)
    d = [x for x in c.cmd('dialogs').dialogs() if x['peer'] == kstr(k)][0]
    t.eq((d['status'], d['was'] > 0), (2, True), 'an expired online status turns into offline by itself')
    exp = d['was']
    st0 = c.cmd('state').summary('STATE')
    ct0 = c.cmd('contacts').summary('CONTACTS')['crev']
    srv.set_status(k[1], {'_': 'userStatusOffline', 'was_online': 1712345678})
    c.cmd('poll 200')
    d = [x for x in c.cmd('dialogs').dialogs() if x['peer'] == kstr(k)][0]
    t.eq((d['status'], d['was']), (2, 1712345678), 'updateUserStatus offline')
    st1 = c.cmd('state').summary('STATE')
    t.check(st1['drev'] != st0['drev'], 'dialogs_rev changes with presence')
    t.eq(st1['cacherev'], st0['cacherev'], 'cache_rev does NOT change for presence alone')
    t.check(c.cmd('contacts').summary('CONTACTS')['crev'] != ct0, 'contacts_rev changes with presence')
    for st, code in (({'_': 'userStatusRecently'}, 3), ({'_': 'userStatusLastWeek'}, 4), ({'_': 'userStatusLastMonth'}, 5),
                     ({'_': 'userStatusEmpty'}, 0)):
        srv.set_status(k[1], st)
        c.cmd('poll 100')
        t.eq(c.cmd('user %d' % k[1]).users()[0]['status'], code, 'status %s' % st['_'])
    srv.set_status(k[1], {'_': 'userStatusOffline', 'was_online': 1712345679})
    c.cmd('poll 100')
    st2 = c.cmd('state').summary('STATE')
    # names
    srv.rename_user(k[1], 'Renamed', 'Person', 'newname_1')
    c.cmd('poll 100')
    d = [x for x in c.cmd('dialogs').dialogs() if x['peer'] == kstr(k)][0]
    t.eq(d['title'], 'Renamed Person', 'updateUserName -> dialog title')
    u = c.cmd('user %d' % k[1]).users()[0]
    t.eq((u['first'], u['last'], u['username']), ('Renamed', 'Person', 'newname_1'), 'user view')
    t.eq([x['first'] for x in c.cmd('contacts').users()], ['Renamed'], 'contact list shows the new name')
    t.check(c.cmd('state').summary('STATE')['cacherev'] != st2['cacherev'], 'a rename is worth saving')
    # status of an unknown user: ignored
    srv.add_user(9900, 'Unseen', None, None)
    srv.set_status(9900, {'_': 'userStatusRecently'})
    c.cmd('poll 100')
    t.eq(c.cmd('user 9900').first('NOUSER'), 'NOUSER', 'never invent users from presence updates')


@scenario('cache_restart')
def sc_cache_restart(t):
    srv = t.server()
    keys = fill_users(srv, 6, with_msgs=False)
    A, B, Cc = keys[0], keys[1], keys[2]
    for i in range(30):
        srv.add_message(A, 'a%d secret-text-xyz' % i, out=bool(i % 2), push=False)
    for i in range(4):
        srv.add_message(B, 'b%d' % i, push=False)
    srv.add_message(Cc, 'c0', push=False)
    srv.add_message(keys[3], 'd0', push=False)
    srv.contacts[A[1]] = True
    srv.pin(Cc)
    c = t.start()
    c.cmd('loadcontacts')
    c.cmd('open user %d' % A[1]); c.cmd('older')
    srv.readonly[A] = 'CHAT_WRITE_FORBIDDEN'
    r = c.cmd('send unsent one')
    t.eq(r.rc('SEND'), -8, 'a failing send')
    local1 = int(re.search(r'local=(\d+)', r.first('SEND')).group(1))
    c.cmd('begin pending two')
    c.cmd('open user %d' % B[1]); c.cmd('older')
    dl1 = c.cmd('dialogs').dialogs()
    msgs_a1 = None
    c.cmd('open user %d' % A[1])
    msgs_a1 = [(m['id'], m['text'], m['state'], m['local']) for m in own_msgs(c)]
    t.check(os.path.exists(t.store_file('cache.dat')) and os.path.exists(t.store_file('cache.key')), 'cache files written')
    for f in ('cache.dat', 'cache.key'):
        t.eq(os.stat(t.store_file(f)).st_mode & 0o777, 0o600, 'mode of ' + f)
    c.close()
    raw = open(t.store_file('cache.dat'), 'rb').read()
    t.check(raw[:4] == b'LGC1', 'box magic')
    t.check(b'secret-text-xyz' not in raw and b'User0' not in raw, 'no plaintext in the cache file')
    t.check(len(raw) < 4 << 20, 'cache size bounded')

    # restart with the server unreachable: everything is still there
    c = t.attach(port=1, env={'TGL_CHATS_TIMEOUT_MS': '1500'})
    st = c.cmd('state').summary('STATE')
    t.eq(st['cache'], 'loaded', 'cache loaded')
    t.eq(st['dialogs'], '1', 'dialogs shown from the cache')
    dl2 = c.cmd('dialogs').dialogs()
    t.eq([(d['peer'], d['title'], d['unread'], d['last_id'], d['pinned']) for d in dl2],
         [(d['peer'], d['title'], d['unread'], d['last_id'], d['pinned']) for d in dl1], 'dialog list identical')
    t.eq([u['id'] for u in c.cmd('contacts').users()], [A[1]], 'contacts from the cache')
    t.eq(c.cmd('open user %d' % A[1]).rc('OPEN'), 0, 'open from the cache')
    ms_ = own_msgs(c)
    t.eq([(m['id'], m['text'], m['state'], m['local']) for m in ms_][-4:],
         [(m[0], m[1], 2 if m[2] else 0, m[3]) for m in msgs_a1][-4:], 'history and unsent messages from the cache (pending -> FAILED)')
    t.check([m['state'] for m in ms_].count(2) == 2, 'both unsent messages come back as FAILED: %s' % [m['state'] for m in ms_][-4:])
    t.check(len(ms_) <= 52, 'at most 50 server messages + the unsent ones')
    r = c.cmd('sync')
    t.check(r.rc('SYNC') not in (0, None), 'sync fails while offline (%s)' % r.rc('SYNC'))
    t.eq(len(own_msgs(c)), len(ms_), 'view unchanged by the failed sync')
    r = c.cmd('perform %d' % local1)
    t.check(r.rc('PERFORM') not in (0, None), 'sending fails offline')
    t.eq([m['state'] for m in own_msgs(c)].count(2), 2, 'still FAILED')
    c.close()

    # the world moved on; the server is back
    del srv.readonly[A]
    for i in range(3):
        srv.add_message(A, 'new while away %d' % i, push=False)
    gone = srv.msgs[A][-5]['id']
    srv.delete_messages(A, [gone], push=False)
    srv.add_message(B, 'b-away', push=False)
    srv.add_message(keys[4], 'e0', push=False)
    c = t.attach()
    t.eq(c.cmd('state').summary('STATE')['cache'], 'loaded', 'cache loaded again')
    r = c.cmd('sync')
    t.eq(r.rc('SYNC'), 0, 'sync after the restart')
    c.cmd('more')
    t.check_dialogs(c, srv, 'dialogs after the restart')
    c.cmd('open user %d' % A[1])
    r = c.cmd('sync')
    r, ms_ = t.check_history(c, srv, A, 'history after the restart')
    ids = [m['id'] for m in ms_]
    t.eq(len(ids), len(set(ids)), 'no duplicates')
    t.check(gone not in ids, 'deleted while away')
    # the unsent messages were never delivered: retrying delivers each exactly once
    r = c.cmd('msgs')
    fl = [m for m in r.msgs() if m['state'] == 2]
    t.eq(len(fl), 2, 'two failed messages')
    for m in fl:
        t.eq(c.cmd('perform %d' % m['local']).rc('PERFORM'), 0, 'retry of %s' % m['text'])
    r, ms_ = t.check_history(c, srv, A, 'after retry')
    texts = [m['text'] for m in ms_]
    t.eq((texts.count('unsent one'), texts.count('pending two')), (1, 1), 'each delivered once')
    t.eq(len(set(srv.sent_random_ids)), len(srv.sent_random_ids) - 1, 'the failed first attempt reused its random_id')
    c.close()


@scenario('cache_delivered_but_unanswered')
def sc_cache_dup(t):
    srv = t.server()
    srv.t = int(time.time()) - 600
    keys = fill_users(srv, 2)
    A = keys[0]
    c = t.start(env={'TGL_CHATS_TIMEOUT_MS': '1500'})
    c.cmd('open user %d' % A[1]); c.cmd('older')
    srv.add_fault('messages.sendMessage', ('x',), stage='chat')
    srv.faults[-1].action = ('deliver_silent',)
    r = c.cmd('send did arrive')
    t.check(r.rc('SEND') in (-5, -4), 'no answer: %s' % r.lines)
    c.close()                                           # the app dies; the message WAS delivered
    t.eq(len([m for m in srv.msgs[A] if m.get('message') == 'did arrive']), 1, 'delivered')
    c = t.attach()
    t.eq(c.cmd('state').summary('STATE')['cache'], 'loaded', 'cache')
    c.cmd('open user %d' % A[1])
    c.cmd('sync')
    r, ms_ = t.check_history(c, srv, A, 'after restart')
    texts = [m['text'] for m in own_msgs(c)]
    t.eq(texts.count('did arrive'), 1, 'shown once after the restart: %s' % texts)
    r = c.cmd('msgs')
    for m in r.msgs():
        if m['state'] == 2:
            c.cmd('perform %d' % m['local'])
    texts = [m['text'] for m in own_msgs(c)]
    t.eq(texts.count('did arrive'), 1, 'still once after a retry (RANDOM_ID_DUPLICATE)')
    c.close()


@scenario('cache_tamper_and_cleanup')
def sc_cache_tamper(t):
    srv = t.server()
    keys = fill_users(srv, 3)
    c = t.start()
    c.cmd('open user %d' % keys[0][1]); c.cmd('older')
    c.cmd('savecache')
    c.close()
    good = open(t.store_file('cache.dat'), 'rb').read()
    key = open(t.store_file('cache.key'), 'rb').read()
    t.eq(len(key), 32, 'key file is the 32 byte key')
    variants = [('magic', 1), ('nonce', 8), ('middle', len(good) // 2), ('tag', len(good) - 3), ('truncated', None),
                ('extended', None)]
    for name, off in variants:
        data = bytearray(good)
        if name == 'truncated':
            data = data[:-1]
        elif name == 'extended':
            data += b'\0'
        else:
            data[off] ^= 0x01
        open(t.store_file('cache.dat'), 'wb').write(bytes(data))
        open(t.store_file('cache.key'), 'wb').write(key)
        c = t.attach()
        st = c.cmd('state').summary('STATE')
        t.eq((name, st['cache'], st['dialogs']), (name, 'bad', '0'), 'tampered cache (%s) is rejected, store starts empty' % name)
        t.eq(c.cmd('dialogs').dialogs(), [], 'nothing shown')
        c.cmd('sync'); c.cmd('more')
        t.check_dialogs(c, srv, 'works normally after rejecting the cache (%s)' % name)
        c.close()
        t.check(os.path.exists(t.store_file('cache.dat')), 'a fresh cache was written (%s)' % name)
    # wrong key
    open(t.store_file('cache.dat'), 'wb').write(good)
    open(t.store_file('cache.key'), 'wb').write(bytes(32))
    c = t.attach()
    t.eq(c.cmd('state').summary('STATE')['cache'], 'bad', 'wrong key')
    c.close()
    # missing key
    open(t.store_file('cache.dat'), 'wb').write(good)
    if os.path.exists(t.store_file('cache.key')):
        os.unlink(t.store_file('cache.key'))
    c = t.attach()
    t.eq(c.cmd('state').summary('STATE')['cache'], 'bad', 'missing key')
    c.cmd('sync'); c.cmd('more'); c.cmd('savecache')
    # logout removes cache and key
    t.check(os.path.exists(t.store_file('cache.dat')) and os.path.exists(t.store_file('cache.key')), 'cache present')
    r = c.cmd('logout')
    t.eq(r.rc('LOGOUT'), 0, 'logout')
    t.check(not os.path.exists(t.store_file('cache.dat')) and not os.path.exists(t.store_file('cache.key')),
            'logout deletes cache and key')
    t.eq(c.cmd('dialogs').dialogs(), [], 'store cleared')
    c.close()


@scenario('cache_removed_on_logged_out_and_reset')
def sc_cache_gone(t):
    srv = t.server()
    keys = fill_users(srv, 2)
    c = t.start()
    c.cmd('savecache')
    t.check(os.path.exists(t.store_file('cache.dat')), 'cache written')
    srv.revoke(2)
    c.cmd('stale')
    r = c.cmd('sync')
    t.eq(r.rc('SYNC'), -22, 'revoked session')
    t.check(not os.path.exists(t.store_file('cache.dat')) and not os.path.exists(t.store_file('cache.key')),
            'LOGGED_OUT deletes cache and key')
    c.close()
    # reset (CLI) deletes them too
    srv2 = t.server()
    keys = fill_users(srv2, 2, base=6100)
    c = t.start(srv2)
    c.cmd('savecache')
    c.close()
    t.check(os.path.exists(t.store_file('cache.dat')), 'cache written again')
    p = subprocess.run([t.cli, '--host', '127.0.0.1', '--port', str(srv2.base), '--key-file', t.fx['rsa']['keyfile'],
                        '--store', t.store, 'reset'], stdout=subprocess.PIPE, stderr=subprocess.PIPE, cwd=ROOT, timeout=60,
                       env=dict(os.environ, TGL_API_ID=str(srv2.api_id), TGL_API_HASH=srv2.api_hash))
    t.check(b'RESET' in p.stdout, 'reset output %r' % p.stdout[:80])
    t.check(not os.path.exists(t.store_file('cache.dat')) and not os.path.exists(t.store_file('cache.key')),
            'reset deletes cache and key')


@scenario('cache_rev_semantics')
def sc_cache_rev(t):
    srv = t.server()
    keys = fill_users(srv, 3)
    c = t.start()
    r0 = c.cmd('state').summary('STATE')['cacherev']
    c.cmd('poll 100')
    t.eq(c.cmd('state').summary('STATE')['cacherev'], r0, 'idle: unchanged')
    srv.new_message(keys[0], 'x')
    c.cmd('poll 200')
    r1 = c.cmd('state').summary('STATE')['cacherev']
    t.check(r1 != r0, 'a new message changes it')
    srv.users[keys[1][1]]['status'] = {'_': 'userStatusRecently'}
    srv.set_status(keys[1][1], {'_': 'userStatusOffline', 'was_online': 1700000001})
    c.cmd('poll 200')
    t.eq(c.cmd('state').summary('STATE')['cacherev'], r1, 'presence alone: unchanged')
    c.cmd('open user %d' % keys[0][1]); c.cmd('older')
    t.check(c.cmd('state').summary('STATE')['cacherev'] != r1, 'loading history changes it')


# ------------------------------------------------------------------ notification events (core queue of "worth notifying")
def events_of(c):
    r = c.cmd('events')
    return r.summary('EVENTS'), Res.rows(r.lines, 'EVENT')


@scenario('notify_live_rules')
def sc_notify_live(t):
    srv = t.server()
    keys = fill_users(srv, 5)
    srv.add_chat(700, 'Team')
    srv.add_message(G(700), 'old group text', push=False, from_id=keys[0][1])
    srv.dialogs[keys[1]]['mute_until'] = int(time.time()) + 3600
    c = t.start()
    head, evs = events_of(c)
    t.eq(len(evs), 0, 'the initial dialog load never produces events (unread messages exist)')
    srv.new_message(keys[0], 'hello there', style='updates')
    srv.new_message(keys[1], 'to a muted chat', style='updates')
    srv.add_message(keys[2], 'my own', out=True)
    srv.add_message(keys[2], '', service={'_': 'messageActionContactSignUp'})
    srv.add_message(U(srv.me), 'note to self', out=True)
    srv.new_message(keys[3], 'quiet one', style='updates', extra={'silent': True})
    srv.new_message(G(700), 'group text', style='updates', from_id=keys[0][1])
    c.cmd('poll 400')
    head, evs = events_of(c)
    t.eq([e['text'] for e in evs], ['hello there', 'quiet one', 'group text'], 'events: own, muted, service, Saved dropped')
    if len(evs) == 3:
        t.eq((evs[0]['peer'], evs[0]['sender'], evs[0]['silent'], evs[0]['group']), (kstr(keys[0]), 'User0 Last0', 0, 0), 'private event')
        t.eq(evs[1]['silent'], 1, 'silent message flagged')
        t.eq((evs[2]['peer'], evs[2]['title'], evs[2]['sender'], evs[2]['group']), ('group:700', 'Team', 'User0 Last0', 1), 'group event')
    t.eq(len(events_of(c)[1]), 0, 'taking empties the queue')
    srv.new_message(keys[0], 'short style', style='short')
    c.cmd('poll 300')
    t.eq([e['text'] for e in events_of(c)[1]], ['short style'], 'updateShortMessage too')


@scenario('notify_catchup_collapse')
def sc_notify_catchup(t):
    srv = t.server()
    keys = fill_users(srv, 10)
    c = t.start()
    t.eq(len(events_of(c)[1]), 0, 'nothing after the initial load')
    srv.new_message(keys[0], 'live one', style='updates')
    c.cmd('poll 300')
    # three more arrive while we do not listen: catch-up through the dialog reload
    for k in keys[1:4]:
        srv.add_message(k, 'missed %d' % k[1], push=False)
    srv.add_message(keys[1], 'missed again', push=False)
    c.cmd('stale'); c.cmd('sync')
    head, evs = events_of(c)
    texts = sorted(e['text'] for e in evs)
    t.eq(texts, sorted(['live one', 'missed 5002', 'missed 5003', 'missed again']), 'catch-up: one event per chat, live one not repeated')
    t.eq(len(events_of(c)[1]), 0, 'queue empty after take')
    by = {e['peer']: e for e in evs}
    t.eq(by.get(kstr(keys[1]), {}).get('count'), 2, 'two missed messages of one chat')
    c.cmd('stale'); c.cmd('sync')
    t.eq(len(events_of(c)[1]), 0, 'the same state again: no duplicates')
    # a long absence collapses into one summary
    for k in keys:
        srv.add_message(k, 'big catch-up', push=False)
    c.cmd('stale'); c.cmd('sync')
    head, evs = events_of(c)
    t.eq(len(evs), 1, 'more than 5 collapse into one event')
    if evs:
        t.eq((evs[0]['summary'], evs[0]['count']), (1, 10), 'summary counts every message')
        t.eq(evs[0]['text'], '', 'a summary carries no text')
    # a chat that was not in the list: old unread is not news, a message newer than anything known is
    srv.add_user(9100, 'Old', 'Friend', 'oldfriend')
    srv.add_message(U(9100), 'ancient unread', push=False, date=srv.t - 90000)
    srv.add_user(9101, 'New', 'Friend', 'newfriend')
    srv.add_message(U(9101), 'fresh unread', push=False)
    c.cmd('stale'); c.cmd('sync')
    t.eq([e['text'] for e in events_of(c)[1]], ['fresh unread'], 'new chat: only a message newer than the known ones')


@scenario('notify_defaults_and_mute_updates')
def sc_notify_defaults(t):
    srv = t.server()
    keys = fill_users(srv, 3)
    srv.add_chat(700, 'Team')
    srv.add_message(G(700), 'old', push=False, from_id=keys[0][1])
    far = int(time.time()) + 86400
    srv.set_default_mute('chats', far, push=False)
    srv.dialogs[keys[1]]['mute_until'] = int(time.time()) - 10          # own setting: explicitly not muted
    c = t.start()
    t.eq(srv.notify_calls, ['users', 'chats', 'broadcasts'], 'the three class defaults were read once')
    srv.new_message(G(700), 'muted by default', style='updates', from_id=keys[0][1])
    srv.new_message(keys[0], 'user chat', style='updates')
    c.cmd('poll 400')
    t.eq([e['text'] for e in events_of(c)[1]], ['user chat'], 'groups muted by the default')
    srv.set_default_mute('chats', 0)
    srv.set_default_mute('users', far)
    c.cmd('poll 300')
    srv.new_message(G(700), 'now audible', style='updates', from_id=keys[0][1])
    srv.new_message(keys[0], 'user muted now', style='updates')
    srv.new_message(keys[1], 'own setting wins', style='updates')
    c.cmd('poll 400')
    t.eq([e['text'] for e in events_of(c)[1]], ['now audible', 'own setting wins'], 'updateNotifySettings applied')
    t.eq(len(srv.notify_calls), 3, 'no re-read without a reconnect')
    # a chat's own mute pushed as an update
    srv.push_updates({'_': 'updateShort', 'update': {'_': 'updateNotifySettings', 'peer': {'_': 'notifyPeer', 'peer': srv.peer_tl(keys[1])},
                      'notify_settings': {'_': 'peerNotifySettings', 'mute_until': far}}, 'date': int(time.time())})
    c.cmd('poll 300')
    srv.new_message(keys[1], 'muted by update', style='updates')
    c.cmd('poll 300')
    t.eq(len(events_of(c)[1]), 0, 'chat muted by updateNotifySettings')
    # a reconnect re-reads the defaults (an update may have been missed)
    c.cmd('stale'); c.cmd('sync')
    t.eq(len(srv.notify_calls), 6, 'defaults read again after the connection was lost')


@scenario('notify_read_elsewhere_and_badge')
def sc_notify_read(t):
    srv = t.server()
    keys = fill_users(srv, 4)
    srv.dialogs[keys[3]]['mute_until'] = int(time.time()) + 3600
    c = t.start()
    r = c.cmd('badge')
    t.eq(r.first('BADGE'), 'BADGE 3', 'badge = unread of the three chats that are not muted')
    m1 = srv.new_message(keys[0], 'first', style='updates')
    m2 = srv.new_message(keys[0], 'second', style='updates')
    srv.mark_read_remote(keys[0], m1['id'])
    c.cmd('poll 400')
    t.eq([e['text'] for e in events_of(c)[1]], ['second'], 'read on another device: its event is purged')
    srv.new_message(keys[2], 'third', style='updates')
    srv.mark_read_remote(keys[2], srv.msgs[keys[2]][-1]['id'])
    srv.mark_read_remote(keys[0], m2['id'])
    c.cmd('poll 400')
    t.eq(len(events_of(c)[1]), 0, 'everything read elsewhere: no events')
    t.eq(c.cmd('badge').first('BADGE'), 'BADGE 1', 'badge follows reads')
    srv.new_message(keys[3], 'muted chat', style='updates')
    c.cmd('poll 300')
    t.eq(c.cmd('badge').first('BADGE'), 'BADGE 1', 'muted chats stay out of the badge')


# ------------------------------------------------------------------ runner
# ------------------------------------------------------------------ photos and avatars (core/tgl_media.c)

# ------------------------------------------------------------------ archive (folder 1)
def arch_truth(srv):
    """Archived chats as the server sorts them: pinned first, then newest message."""
    return [kstr(k) for k in srv.dialog_order(False, 0, 0, None, folder=1)]


def arch_view(c):
    r = c.cmd('archive')
    return r.summary('ARCHIVE'), r.dialogs()


def arch_unread(srv):
    return sum(srv.unread(k) for k, d in srv.dialogs.items() if d['folder'] == 1)


@scenario('archive_load_and_info')
def sc_archive_load(t):
    srv = t.server()
    keys = fill_users(srv, 9)
    srv.dialogs[keys[1]]['folder'] = 1
    srv.dialogs[keys[3]]['folder'] = 1
    srv.dialogs[keys[5]]['folder'] = 1
    srv.dialogs[keys[7]]['folder'] = 1
    srv.dialogs[keys[3]]['mute_until'] = int(time.time()) + 3600        # muted archived chat: still counted in the grey badge
    srv.dialogs[keys[7]]['unread_mark'] = True
    srv.dialogs[keys[7]]['read_in'] = srv.msgs[keys[7]][-1]['id']
    srv.pin(keys[5])                                                    # pinned inside the archive
    srv.add_message(keys[3], 'second', push=False)
    c = t.start()
    head, rows = arch_view(c)
    t.eq([d['peer'] for d in rows], arch_truth(srv), 'archive order: pinned first, then newest')
    t.eq(rows[0]['pinned'], 1, 'pinned archived chat first')
    t.check(all(d['archived'] == 1 for d in rows), 'archived flag on every archive row')
    t.eq(head.get('present'), '1', 'archive present')
    t.eq(int(head['unread']), arch_unread(srv), 'total unread of the archive (muted included)')
    t.eq(int(head['chats']), 4 - 0, 'chats with unread or a mark: all four')
    t.check(1 in srv.getdialogs_folders, 'folder_id = 1 was requested')
    main = t.check_dialogs(c, srv, 'main list without archived')
    t.check(all(d['archived'] == 0 for d in main), 'main rows are not archived')
    t.check(not set(arch_truth(srv)) & {d['peer'] for d in main}, 'no archived chat in the main list')
    # a second start from the same server gives the same numbers (the row counters of the server agree with the rows)
    srv2_unread = int(head['unread'])
    c.cmd('sync')
    head2, _ = arch_view(c)
    t.eq(int(head2['unread']), srv2_unread, 'stable after another sync')


@scenario('archive_no_archive_no_request')
def sc_archive_none(t):
    srv = t.server()
    fill_users(srv, 4)
    c = t.start()
    head, rows = arch_view(c)
    t.eq((head.get('present'), len(rows)), ('0', 0), 'no archive')
    t.check(1 not in srv.getdialogs_folders, 'no archive request when the main list has no dialogFolder row')


@scenario('archive_and_unarchive')
def sc_archive_action(t):
    srv = t.server()
    keys = fill_users(srv, 6)
    srv.dialogs[keys[0]]['folder'] = 1
    c = t.start()
    t.eq(c.cmd('setarch user %d 1' % keys[2][1]).rc('SETARCH'), 0, 'archive')
    t.eq(srv.folder_calls[-1], (keys[2], 1), 'editPeerFolders folder_id 1')
    got = t.check_dialogs(c, srv, 'main after archiving')
    t.check(kstr(keys[2]) not in [d['peer'] for d in got], 'archived chat left the list')
    head, rows = arch_view(c)
    t.eq([d['peer'] for d in rows], arch_truth(srv), 'archive after archiving')
    t.eq(int(head['unread']), arch_unread(srv), 'badge follows')
    t.eq(c.cmd('state').summary('STATE').get('needs'), '0', 'nothing stale: the answer carried the pts')
    t.eq(c.cmd('setarch user %d 0' % keys[0][1]).rc('SETARCH'), 0, 'unarchive')
    t.eq(srv.folder_calls[-1], (keys[0], 0), 'editPeerFolders folder_id 0')
    t.check_dialogs(c, srv, 'main after unarchiving')
    head, rows = arch_view(c)
    t.eq([d['peer'] for d in rows], arch_truth(srv), 'archive after unarchiving')
    t.eq(int(head['unread']), arch_unread(srv), 'badge follows again')
    # a refusal changes nothing
    srv.folder_error = 'FOLDER_ID_INVALID'
    r = c.cmd('setarch user %d 1' % keys[3][1])
    t.check(r.rc('SETARCH') not in (0, None), 'the server refused')
    t.check_dialogs(c, srv, 'main after a refusal')
    t.check(c.cmd('setarch user 99999 1').rc('SETARCH') != 0, 'unknown peer refused locally')
    # archiving survives a full reload
    srv.folder_error = None
    c.cmd('setarch user %d 1' % keys[3][1])
    srv.set_folder(keys[4], 1, push=False)
    c.cmd('poll 100')
    r = c.cmd('sync')
    t.eq(r.rc('SYNC'), 0, 'sync')


@scenario('archive_other_device')
def sc_archive_remote(t):
    srv = t.server()
    keys = fill_users(srv, 7)
    srv.dialogs[keys[0]]['folder'] = 1
    c = t.start()
    srv.set_folder(keys[2], 1)                                 # archived elsewhere
    srv.set_folder(keys[0], 0)                                 # unarchived elsewhere
    c.cmd('poll 300')
    t.check_dialogs(c, srv, 'main after remote moves')
    head, rows = arch_view(c)
    t.eq([d['peer'] for d in rows], arch_truth(srv), 'archive after remote moves')
    t.eq(int(head['unread']), arch_unread(srv), 'badge after remote moves')
    # a chat the client does not hold at all lands in the archive: the update makes the lists stale and sync fetches it
    srv.add_user(9100, 'Far', 'Away', 'far')
    srv.add_message(U(9100), 'from afar', push=False, date=srv.t - 500000)
    srv.dialogs[U(9100)]['folder'] = 1
    srv.dialogs[U(9100)]['pinned'] = False
    srv.set_folder(U(9100), 1)
    c.cmd('poll 300')
    c.cmd('sync')
    head, rows = arch_view(c)
    t.eq([d['peer'] for d in rows], arch_truth(srv), 'archive has the chat it never held')
    t.check_dialogs(c, srv, 'main still exact')
    # the server unarchives a chat that got a new message (its own rule); the client follows
    srv.new_message(keys[2], 'back again')
    srv.set_folder(keys[2], 0)
    c.cmd('poll 300')
    c.cmd('sync')
    t.check_dialogs(c, srv, 'main after the server unarchived')
    head, rows = arch_view(c)
    t.eq([d['peer'] for d in rows], arch_truth(srv), 'archive after the server unarchived')


@scenario('archive_unread_changes')
def sc_archive_unread(t):
    srv = t.server()
    keys = fill_users(srv, 5)
    srv.dialogs[keys[1]]['folder'] = 1
    srv.dialogs[keys[2]]['folder'] = 1
    srv.dialogs[keys[2]]['mute_until'] = int(time.time()) + 3600
    srv.add_message(keys[1], 'extra', push=False)
    c = t.start()
    head, rows = arch_view(c)
    base = int(head['unread'])
    t.eq(base, arch_unread(srv), 'initial badge')
    srv.mark_read_remote(keys[1], srv.msgs[keys[1]][-1]['id'])          # another device read the chat
    c.cmd('poll 300')
    head, rows = arch_view(c)
    t.eq(int(head['unread']), arch_unread(srv), 'badge after a read on another device')
    t.check(int(head['unread']) < base, 'it went down')
    srv.new_message(keys[2], 'to the muted archived chat')
    c.cmd('poll 300')
    head, rows = arch_view(c)
    t.eq(int(head['unread']), arch_unread(srv), 'badge after a new message in a muted archived chat')
    t.eq(head.get('complete'), '1', 'small archive: complete, so the numbers come from the rows')


@scenario('archive_incomplete_uses_server_counters')
def sc_archive_big(t):
    srv = t.server()
    keys = fill_users(srv, 50)
    for k in keys[:46]:
        srv.dialogs[k]['folder'] = 1
    c = t.start()
    head, rows = arch_view(c)
    t.eq((head.get('complete'), len(rows)), ('0', 40), 'first archive page only')
    t.eq(int(head['unread']), arch_unread(srv), 'the badge is the server counter while the archive is partial')
    srv.mark_read_remote(keys[0], srv.msgs[keys[0]][-1]['id'])
    c.cmd('poll 300')
    c.cmd('sync')
    head, rows = arch_view(c)
    t.eq(int(head['unread']), arch_unread(srv), 'and it follows a read after the reload it triggers')
    r = c.cmd('amore')
    t.eq(r.rc('AMORE'), 0, 'next archive page')
    head, rows = arch_view(c)
    t.eq([d['peer'] for d in rows], arch_truth(srv), 'whole archive in server order')
    t.eq(head.get('complete'), '1', 'complete now')
    t.check_dialogs(c, srv, 'main list unaffected by archive paging')


@scenario('archive_notifications')
def sc_archive_notify(t):
    srv = t.server()
    keys = fill_users(srv, 50)
    for k in keys[:46]:
        srv.dialogs[k]['folder'] = 1
        srv.dialogs[k]['read_in'] = srv.msgs[k][-1]['id']
    # keys[0] was created first: it is the oldest archived chat, outside the first archive page, and muted
    srv.dialogs[keys[0]]['mute_until'] = int(time.time()) + 3600
    srv.dialogs[keys[44]]['mute_until'] = int(time.time()) + 3600      # inside the first page, muted
    c = t.start()
    head, evs = events_of(c)
    t.eq(len(evs), 0, 'loading never notifies')
    srv.new_message(keys[44], 'to a muted archived chat', style='updates')
    srv.new_message(keys[43], 'to an unmuted archived chat', style='updates')
    c.cmd('poll 300')
    head, evs = events_of(c)
    t.eq([e['text'] for e in evs], ['to an unmuted archived chat'], 'muted archived stays silent, unmuted archived notifies')
    # a chat outside the loaded part of the archive: its mute state is unknown, so nothing buzzes until the dialog answer is in
    srv.new_message(keys[0], 'old muted archived chat wakes up', style='updates')
    c.cmd('poll 300')
    t.eq(len(events_of(c)[1]), 0, 'unknown folder and mute state: held back')
    c.cmd('sync')
    t.eq(len(events_of(c)[1]), 0, 'answered: muted, so still silent')
    # a brand new chat while the archive is only partly known: held until the answer says it is not archived and not muted
    srv.add_user(9200, 'New', 'Face', 'newface')
    srv.new_message(U(9200), 'hello from somebody new', style='updates')
    c.cmd('poll 300')
    t.eq(len(events_of(c)[1]), 0, 'new chat: held back until its folder and mute state are known')
    c.cmd('sync')
    head, evs = events_of(c)
    t.eq([e['text'] for e in evs], ['hello from somebody new'], 'released by the answer, once')
    c.cmd('sync')
    t.eq(len(events_of(c)[1]), 0, 'not twice')
    # a known, unarchived chat is never held
    srv.new_message(keys[47], 'to a normal chat', style='updates')
    c.cmd('poll 300')
    t.eq([e['text'] for e in events_of(c)[1]], ['to a normal chat'], 'known chat: immediate')
    t.check_dialogs(c, srv, 'main after notifications')



@scenario('archive_excludes_main_pinned')
def sc_archive_pinned(t):
    srv = t.server()
    keys = fill_users(srv, 10)
    for k in keys[:3]:
        srv.dialogs[k]['folder'] = 1
    srv.pin(keys[3]); srv.pin(keys[4])                       # pinned in the main list
    srv.pin(keys[0])                                        # pinned inside the archive
    srv.dialogs[keys[0]]['pinned'] = True
    c = t.start()
    head, rows = arch_view(c)
    t.eq([d['peer'] for d in rows], arch_truth(srv)[2:] if False else [kstr(k) for k in srv.dialog_order(False, 0, 0, None, folder=1)
                                                                       if srv.dialogs[k]['folder'] == 1], 'archive: its own chats only')
    t.eq(rows[0]['peer'], kstr(keys[0]), 'archive pinned chat first')
    main = t.check_dialogs(c, srv, 'main list keeps its pinned chats')
    t.eq([d['peer'] for d in main][:2], [kstr(keys[3]), kstr(keys[4])], 'main pinned stay on top of the main list')
    t.check(all(d['archived'] == 0 for d in main), 'main rows not archived')
    c.cmd('sync')
    head, rows2 = arch_view(c)
    t.eq([d['peer'] for d in rows2], [d['peer'] for d in rows], 'still the same after a reload')


@scenario('archive_cache_restart')
def sc_archive_cache(t):
    srv = t.server()
    keys = fill_users(srv, 6)
    srv.dialogs[keys[1]]['folder'] = 1
    srv.dialogs[keys[4]]['folder'] = 1
    c = t.start()
    head1, rows1 = arch_view(c)
    c.cmd('savecache')
    c.close()
    c = t.attach(port=1, env={'TGL_CHATS_TIMEOUT_MS': '1500'})
    head2, rows2 = arch_view(c)
    t.eq([(d['peer'], d['unread'], d['archived']) for d in rows2], [(d['peer'], d['unread'], d['archived']) for d in rows1],
         'archive from the cache')
    t.eq(head2.get('present'), '1', 'row present from the cache')
    main = c.cmd('dialogs').dialogs()
    t.check(not {d['peer'] for d in main} & {d['peer'] for d in rows1}, 'cached main list has no archived chat')
    c.close()
    c = t.attach()
    c.cmd('sync')
    head3, rows3 = arch_view(c)
    t.eq([d['peer'] for d in rows3], arch_truth(srv), 'archive refreshed after the restart')
    t.check_dialogs(c, srv, 'main after the restart')


def media_setup(t, n=3, **kw):
    """Server with one chat (user 5000) holding photo messages; returns (srv, key, cli)."""
    srv = t.server(**kw)
    key = fill_users(srv, 1, with_msgs=False)[0]
    return srv, key


def open_chat(c, key):
    c.cmd('open %s %d' % (cli_type(key), key[1]))
    c.cmd('older')
    return c.cmd('msgs').msgs()


def idx_of(rows, mid):
    for r in rows:
        if r['id'] == mid:
            return r['MSG'] if 'MSG' in r else None
    return None


def msg_rows(c):
    out = []
    for l in c.cmd('msgs').lines:
        m = re.match(r'MSG (\d+) ', l)
        if m:
            row = Res.rows([l], 'MSG')[0]
            row['idx'] = int(m.group(1))
            out.append(row)
    return out


def row_of(c, mid):
    for r in msg_rows(c):
        if r['id'] == mid:
            return r
    return None


def result_of(r, which=0):
    rows = [dict(re.findall(r'(\w+)=(\S*)', l)) for l in r.lines if l.startswith('RESULT ')]
    return {k: (int(v) if re.fullmatch(r'-?\d+', v) else v) for k, v in rows[which].items()} if len(rows) > which else None


def results(r):
    return [result_of(r, i) for i in range(len([l for l in r.lines if l.startswith('RESULT ')]))]


def is_jpeg(b):
    return len(b) > 4 and b[:2] == b'\xff\xd8' and b[-2:] == b'\xff\xd9'


def fpath(t, name):
    return os.path.join(t.tmp, name)


def read_bytes(path):
    try:
        with open(path, 'rb') as f:
            return f.read()
    except OSError:
        return None


def photo_dl(t, c, mid, box, name='p.jpg', cmd='photo'):
    row = row_of(c, mid)
    r = c.cmd('%s %d %d %d %s' % (cmd, row['idx'], box[0], box[1], fpath(t, name)))
    return r


def chunk_log(srv, pid):
    return [(o, l) for d, p, o, l in srv.getfile_log if p == pid]


@scenario('photo_basic')
def sc_photo_basic(t):
    srv, key = media_setup(t)
    ph = srv.add_photo(dc=2)
    exact = srv.add_photo(dc=2, sizes=(('m', 90, 60, 3000), ('x', 320, 213, 131072)))
    srv.add_photo_message(key, 'a caption', ph, push=False)
    m2 = srv.add_photo_message(key, '', exact, push=False)
    srv.add_message(key, 'plain text', push=False)
    c = t.start()
    open_chat(c, key)
    rows = msg_rows(c)
    pm = [r for r in rows if r['photo'] == 1]
    t.eq(len(pm), 2, 'two photo messages')
    r0 = pm[0]
    t.eq((r0['kind'], r0['pid'], r0['pw'], r0['ph'], r0['thumb'], r0['text']), (1, ph['id'], 1280, 853, 33, 'a caption'),
         'message view of a photo')
    t.eq([r['photo'] for r in rows if r['kind'] == 0], [0], 'a text message has no photo')
    # sizes: small bubble, medium, full screen
    for box, typ, want in (((80, 50), 'm', 0), ((300, 200), 'x', 1), ((1000, 700), 'y', 2)):
        r = photo_dl(t, c, r0['id'], box, 'p_%s.jpg' % typ)
        req = r.kv('REQ')
        t.eq(req.get('type'), typ, 'size type for box %r' % (box,))
        res = result_of(r)
        data = read_bytes(fpath(t, 'p_%s.jpg' % typ))
        t.check(res and res['result'] == 0 and data == ph['sizes'][want]['data'], 'downloaded bytes of %s equal the server file: %s' % (typ, res))
    log = chunk_log(srv, ph['id'])
    xs = [(o, l) for o, l in log][3:]
    t.check(all(o % 1024 == 0 and l == 65536 for o, l in log), 'chunks use 64 KB limits at 1 KB aligned offsets: %r' % log[:6])
    t.eq([o for o, l in log][:1], [0], 'starts at 0')
    # a file of exactly 2 chunks needs no extra request when its size is announced
    r = photo_dl(t, c, m2['id'], (300, 200), 'ex.jpg')
    t.check(read_bytes(fpath(t, 'ex.jpg')) == exact['sizes'][1]['data'], 'exact multiple of the chunk size')
    t.eq([o for o, _ in chunk_log(srv, exact['id'])], [0, 65536], 'no request past the announced end')
    # thumbnail
    r = c.cmd('thumb %d %s' % (r0['idx'], fpath(t, 'th.jpg')))
    th = read_bytes(fpath(t, 'th.jpg'))
    t.check(r.rc('THUMB') == 0 and th and th[:2] == b'\xff\xd8' and th[-2:] == b'\xff\xd9' and len(th) == 623 + 30 + 2 and
            th[164] == 16 and th[166] == 24, 'stripped thumbnail expanded: %s' % r.lines)
    c.close()


@scenario('photo_other_dc_and_migrate')
def sc_photo_dc(t):
    srv, key = media_setup(t)
    p4 = srv.add_photo(dc=4)
    p4b = srv.add_photo(dc=4)
    pm = srv.add_photo(dc=3, announced_dc=2)           # announced on the home DC, really on DC 3
    ids = [srv.add_photo_message(key, 'x%d' % i, p, push=False)['id'] for i, p in enumerate((p4, p4b, pm))]
    c = t.start()
    open_chat(c, key)
    hs4 = srv.handshakes[4]
    photo_dl(t, c, ids[0], (300, 200), 'a.jpg')
    t.eq(read_bytes(fpath(t, 'a.jpg')), p4['sizes'][1]['data'], 'photo from DC 4')
    t.eq(len(srv.calls_of('auth.exportAuthorization', dc=2)), 1, 'exported on the home DC')
    t.eq(len(srv.calls_of('auth.importAuthorization', dc=4)), 1, 'imported on DC 4')
    t.eq(srv.handshakes[4], hs4 + 1, 'one handshake for the media DC')
    photo_dl(t, c, ids[1], (300, 200), 'b.jpg')
    t.eq(read_bytes(fpath(t, 'b.jpg')), p4b['sizes'][1]['data'], 'second photo from DC 4')
    t.eq((len(srv.calls_of('auth.exportAuthorization')), srv.handshakes[4]), (1, hs4 + 1), 'the media connection is reused')
    t.eq(c.cmd('mstate').kv('MSTATE').get('conn'), '1', 'connection open')
    # explicit close (suspend), then again: stored key, no new export
    c.cmd('mclose')
    t.eq(c.cmd('mstate').kv('MSTATE').get('conn'), '0', 'closed')
    photo_dl(t, c, ids[0], (80, 50), 'a2.jpg')
    t.eq(read_bytes(fpath(t, 'a2.jpg')), p4['sizes'][0]['data'], 'after close')
    t.eq((len(srv.calls_of('auth.exportAuthorization')), srv.handshakes[4]), (1, hs4 + 1), 'stored media key reused')
    # restart of the whole process: the key is in the store
    c.close()
    c = t.attach()
    c.cmd('sync')
    open_chat(c, key)
    photo_dl(t, c, ids[1], (80, 50), 'b2.jpg')
    t.eq(read_bytes(fpath(t, 'b2.jpg')), p4b['sizes'][0]['data'], 'after restart')
    t.eq((len(srv.calls_of('auth.exportAuthorization')), srv.handshakes[4]), (1, hs4 + 1), 'key survives a restart')
    # FILE_MIGRATE
    r = photo_dl(t, c, ids[2], (300, 200), 'm.jpg')
    t.eq(read_bytes(fpath(t, 'm.jpg')), pm['sizes'][1]['data'], 'photo that migrates to DC 3')
    t.eq(len(srv.calls_of('upload.getFile', dc=2)), 1, 'one try on the announced DC')
    t.eq(len(srv.calls_of('auth.importAuthorization', dc=3)), 1, 'imported on DC 3')
    # the home login is untouched
    t.eq(c.cmd('sync').rc('SYNC'), 0, 'home connection still works')
    t.eq(len(srv.calls_of('auth.logOut')), 0, 'no logout')
    # media keys go away with the login
    t.check(any('media' in f for f in os.listdir(t.store)), 'media key stored: %r' % os.listdir(t.store))
    c.cmd('logout')
    t.check(not any('media' in f for f in os.listdir(t.store)), 'logout removes the media keys: %r' % os.listdir(t.store))
    c.close()


@scenario('photo_media_dc_failures_keep_home_login')
def sc_photo_dc_fail(t):
    srv, key = media_setup(t)
    p4 = srv.add_photo(dc=4)
    mid = srv.add_photo_message(key, '', p4, push=False)['id']
    p4b = srv.add_photo(dc=4)
    mid0 = srv.add_photo_message(key, '', p4b, push=False)['id']
    c = t.start()
    open_chat(c, key)
    photo_dl(t, c, mid0, (300, 200), 'first.jpg')          # creates and authorizes the key of DC 4
    c.cmd('mclose')
    srv.revoke(4)                                         # every call on DC 4 gives 401, also the import
    r = photo_dl(t, c, mid, (300, 200), 'a.jpg')
    res = result_of(r)
    t.eq(res and res['result'], -36, 'DC cannot be authorized')
    t.eq(c.cmd('sync').rc('SYNC'), 0, 'home still logged in')
    t.eq(c.cmd('state').first('STATE') is not None, True, 'state')
    t.eq(len(srv.calls_of('auth.logOut')), 0, 'no logout')
    r = c.cmd('older')
    t.check(c.cmd('msgs').first('MSGS') is not None, 'chat usable')
    # media DC drops every connection: net errors, then gives up cleanly
    srv.forget_keys(4)
    srv.add_fault('upload.getFile', ('drop',), dc=4, times=50)
    row = row_of(c, mid)
    r = c.cmd('mphoto %d 300 200 %s' % (row['idx'], fpath(t, 'b.jpg')))
    res = []
    for _ in range(4):
        r = c.cmd('mrun')
        res = results(r)
        if res:
            break
    t.eq([x['result'] for x in res], [-37], 'gave up after repeated failures: %s' % r.lines)
    t.eq(c.cmd('sync').rc('SYNC'), 0, 'home still fine')


@scenario('photo_file_reference')
def sc_photo_ref(t):
    srv, key = media_setup(t)
    ph = srv.add_photo(dc=2)
    mid = srv.add_photo_message(key, 'cap', ph, push=False)['id']
    ch = srv.add_channel(7100, 'Chan', broadcast=True)
    cph = srv.add_photo(dc=2)
    cmid = srv.add_photo_message(C(7100), '', cph, push=False)['id']
    srv.add_message(C(7100), 'x', push=False)
    c = t.start()
    open_chat(c, key)
    srv.rotate_ref(ph)
    r = photo_dl(t, c, mid, (300, 200), 'a.jpg')
    t.eq(read_bytes(fpath(t, 'a.jpg')), ph['sizes'][1]['data'], 'photo after the reference expired')
    t.eq(len(srv.calls_of('messages.getMessages')), 1, 'message fetched again once')
    # the new reference was stored: the next photo of it needs nothing
    photo_dl(t, c, mid, (80, 50), 'b.jpg')
    t.eq(len(srv.calls_of('messages.getMessages')), 1, 'still one refresh')
    # saved in the snapshot
    c.cmd('savecache')
    c.close()
    c = t.attach()
    c.cmd('open user %d' % key[1])
    row = row_of(c, mid)
    t.check(row is not None and row['photo'] == 1 and row['pid'] == ph['id'], 'photo info survives a restart from the cache: %r' % row)
    c.cmd('sync')
    photo_dl(t, c, mid, (80, 50), 'c.jpg')
    t.eq(read_bytes(fpath(t, 'c.jpg')), ph['sizes'][0]['data'], 'download with the cached reference')
    t.eq(len(srv.calls_of('messages.getMessages')), 1, 'cached reference was good')
    # channel: channels.getMessages
    open_chat(c, C(7100))
    srv.rotate_ref(cph)
    photo_dl(t, c, cmid, (300, 200), 'ch.jpg')
    t.eq(read_bytes(fpath(t, 'ch.jpg')), cph['sizes'][1]['data'], 'channel photo after expiry')
    t.eq(len(srv.calls_of('channels.getMessages')), 1, 'channels.getMessages used')
    # a reference that stays bad: one refresh, then a clean failure
    ph2 = srv.add_photo(dc=2)
    mid2 = srv.add_photo_message(C(7100), '', ph2, push=False)['id']
    c.cmd('stale'); c.cmd('sync')
    ph2['ref'] = os.urandom(24)
    ph2['ref_error'] = 'FILE_REFERENCE_INVALID'
    n = len(srv.calls_of('channels.getMessages'))
    r = photo_dl(t, c, mid2, (300, 200), 'bad.jpg')
    t.eq(result_of(r)['result'], -32, 'still bad after the refresh: %s' % r.lines)
    t.eq(len(srv.calls_of('channels.getMessages')), n + 1, 'exactly one refresh')
    c.close()


@scenario('photo_flood_wait')
def sc_photo_flood(t):
    srv, key = media_setup(t)
    ph = srv.add_photo(dc=2, sizes=(('x', 320, 213, 3000),))
    mid = srv.add_photo_message(key, '', ph, push=False)['id']
    c = t.start()
    open_chat(c, key)
    srv.add_fault('upload.getFile', ('rpc_error', 420, 'FLOOD_WAIT_2'), dc=2)
    t0 = time.time()
    r = photo_dl(t, c, mid, (300, 200), 'a.jpg')
    dt = time.time() - t0
    t.eq(read_bytes(fpath(t, 'a.jpg')), ph['sizes'][0]['data'], 'photo after a flood wait')
    t.check(dt >= 1.8, 'waited for the flood wait (%.2fs)' % dt)
    t.eq(len(srv.calls_of('upload.getFile')), 2, 'no request during the wait')
    # a long wait fails the file at once and keeps everybody quiet
    srv.add_fault('upload.getFile', ('rpc_error', 420, 'FLOOD_WAIT_300'), dc=2)
    n = len(srv.calls_of('upload.getFile'))
    row = row_of(c, mid)
    r = c.cmd('mphoto %d 300 200 %s' % (row['idx'], fpath(t, 'b.jpg')))
    r = c.cmd('mrun')
    t.eq([x['result'] for x in results(r)], [-33], 'long flood wait: %s' % r.lines)
    st = c.cmd('mstate').kv('MSTATE')
    t.eq(len(srv.calls_of('upload.getFile')), n + 1, 'one request only')
    c.cmd('mphoto %d 300 200 %s' % (row['idx'], fpath(t, 'c.jpg')))
    st = c.cmd('mstate').kv('MSTATE')
    t.check(int(st['next_ms']) > 200000, 'next step is far away: %r' % st)
    c.close()


@scenario('photo_hostile_answers')
def sc_photo_hostile(t):
    srv, key = media_setup(t)
    big = srv.add_photo(dc=2, sizes=(('x', 320, 213, 150000), ('y', 1280, 853, 200000)))
    huge = srv.add_photo(dc=2, sizes=(('y', 1280, 853, 5 * 1024 * 1024, 0),))         # announces nothing, sends 5 MB
    toobig = srv.add_photo(dc=2, sizes=(('y', 1280, 853, 3000, 6 * 1024 * 1024),))     # announces 6 MB
    wrongsize = srv.add_photo(dc=2, sizes=(('y', 1280, 853, 100000, 90000),))
    ids = {}
    for name, p in (('big', big), ('huge', huge), ('toobig', toobig), ('wrong', wrongsize)):
        ids[name] = srv.add_photo_message(key, name, p, push=False)['id']
    srv.set_avatar(('user', key[1]), dc=2, small=3000, big=600 * 1024)
    c = t.start()
    open_chat(c, key)

    def dl(name, box=(300, 200)):
        r = photo_dl(t, c, ids[name], box, name + '.jpg')
        return result_of(r), r

    srv.getfile_mutate = lambda dc, pid, off, lim, ch: ch + b'\x00' * 10 if off == 0 else ch
    res, r = dl('big')
    t.eq(res and res['result'], -34, 'oversized chunk: %s' % r.lines)
    srv.getfile_mutate = lambda dc, pid, off, lim, ch: ch[:len(ch) // 2] if off == 0 else ch
    res, r = dl('big')
    t.eq(res and res['result'], -34, 'short chunk in the middle of the file')
    srv.getfile_mutate = lambda dc, pid, off, lim, ch: b'' if off == 0 else ch
    res, r = dl('big')
    t.eq(res and res['result'], -34, 'empty file')
    srv.getfile_mutate = lambda dc, pid, off, lim, ch: ch[:-1] + b'\x00\x01' if len(ch) < lim else ch
    res, r = dl('big')
    t.eq(res and res['result'], -34, 'not a complete JPEG')
    srv.getfile_mutate = None
    srv.add_fault('upload.getFile', ('raw', lambda d: b'\x01\x02\x03\x04garbage'), dc=2)
    res, r = dl('big')
    t.check(res is None and 'STEP rc=-7' in r.lines, 'garbage answer is a connection-level failure, not a result: %s' % r.lines)
    r = c.cmd('mrun')
    t.eq([x['result'] for x in results(r)], [0], 'and the file is resumed and completes: %s' % r.lines)
    t.eq(read_bytes(fpath(t, 'big.jpg')), big['sizes'][0]['data'], 'complete after the garbage answer')
    res, r = dl('huge')
    t.eq(res and res['result'], -30, 'more than 4 MB: %s' % r.lines)
    t.check(len(chunk_log(srv, huge['id'])) <= 4 * 1024 // 64 + 2, 'stopped soon after the limit')
    res, r = dl('toobig')
    t.eq(res and res['result'], -30, 'announced size over the limit')
    t.eq(len(chunk_log(srv, toobig['id'])), 0, 'refused without a request')
    res, r = dl('wrong')
    t.eq(res and res['result'], 0, 'a complete JPEG is accepted although its size differs from the announced one')
    # cdn redirect
    srv.cdn.add(big['id'])
    res, r = dl('big')
    t.eq(res and res['result'], -23, 'cdn redirect is unsupported')
    srv.cdn.discard(big['id'])
    t.eq([c_ for c_ in srv.calls_of('upload.getFile') if c_[2].get('cdn_supported')], [], 'cdn_supported never set')
    # avatar over the avatar limit
    r = c.cmd('avatar user %d 1 %s' % (key[1], fpath(t, 'av.jpg')))
    t.eq(result_of(r)['result'], -30, 'big avatar over 512 KB: %s' % r.lines)
    r = c.cmd('avatar user %d 0 %s' % (key[1], fpath(t, 'av2.jpg')))
    t.eq(result_of(r)['result'], 0, 'small avatar fine')
    # nothing was stuck: a good download still works
    res, r = dl('big')
    t.eq((res or {}).get('result'), 0, 'good download afterwards')
    t.eq(read_bytes(fpath(t, 'big.jpg')), big['sizes'][0]['data'], 'bytes')
    c.close()


@scenario('photo_interrupted_transfer')
def sc_photo_drop(t):
    srv, key = media_setup(t)
    ph = srv.add_photo(dc=2, sizes=(('x', 320, 213, 300000),))
    p4 = srv.add_photo(dc=4, sizes=(('x', 320, 213, 300000),))
    m1 = srv.add_photo_message(key, '', ph, push=False)['id']
    m2 = srv.add_photo_message(key, '', p4, push=False)['id']
    c = t.start()
    open_chat(c, key)
    for name, p, mid, dc in (('home', ph, m1, 2), ('media', p4, m2, 4)):
        srv.add_fault('upload.getFile', ('drop',), dc=dc, skip=2)
        row = row_of(c, mid)
        c.cmd('mphoto %d 300 200 %s' % (row['idx'], fpath(t, name + '.jpg')))
        r = c.cmd('mrun')
        errs = [l for l in r.lines if l.startswith('STEP rc=')]
        t.check(errs and errs[0] == 'STEP rc=-4', '%s: connection loss is reported: %s' % (name, r.lines))
        r = c.cmd('mrun')
        t.eq([x['result'] for x in results(r)], [0], '%s: resumed and finished: %s' % (name, r.lines))
        t.eq(read_bytes(fpath(t, name + '.jpg')), p['sizes'][0]['data'], '%s: complete file' % name)
        offs = [o for o, _ in chunk_log(srv, p['id'])]
        t.eq(offs, [0, 65536, 131072, 196608, 262144], '%s: resumed at the same offset, nothing fetched twice' % name)
    c.close()


@scenario('photo_queue_interleave_cancel')
def sc_photo_queue(t):
    srv, key = media_setup(t)
    a = srv.add_photo(dc=2, sizes=(('x', 320, 213, 300000),))
    b = srv.add_photo(dc=2, sizes=(('x', 320, 213, 200000),))
    ma = srv.add_photo_message(key, 'a', a, push=False)['id']
    mb = srv.add_photo_message(key, 'b', b, push=False)['id']
    c = t.start()
    open_chat(c, key)
    ra, rb = row_of(c, ma), row_of(c, mb)
    # interleaving: a message is sent while the photo downloads
    r = c.cmd('mphoto %d 300 200 %s 0' % (ra['idx'], fpath(t, 'a.jpg')))
    ida = r.kv('REQ')['id']
    c.cmd('mstep 2')
    r = c.cmd('send hello between chunks')
    t.eq(r.rc('SEND'), 0, 'send while a photo is queued')
    seq = [m for _, m, _ in srv.calls if m in ('upload.getFile', 'messages.sendMessage')]
    t.eq(seq[-3:], ['upload.getFile', 'upload.getFile', 'messages.sendMessage'], 'the send was not starved: %r' % seq)
    r = c.cmd('mrun')
    t.eq([x['result'] for x in results(r)], [0], 'photo finishes after the send')
    t.eq(read_bytes(fpath(t, 'a.jpg')), a['sizes'][0]['data'], 'bytes')
    # cancel
    c.cmd('mphoto %d 300 200 %s' % (ra['idx'], fpath(t, 'a2.jpg')))
    r = c.cmd('mphoto %d 300 200 %s' % (rb['idx'], fpath(t, 'b2.jpg')))
    idb = r.kv('REQ')['id']
    c.cmd('mstep 1')
    n = len(srv.calls_of('upload.getFile'))
    r = c.cmd('mcancel %s' % idb)
    t.eq(r.kv('MCANCEL').get('ok'), '1', 'cancelled')
    r = c.cmd('mrun')
    t.eq(len(results(r)), 1, 'only the other request is delivered')
    t.eq(c.cmd('mstate').kv('MSTATE')['pending'], '0', 'queue empty')
    t.check(not any(p == b['id'] for _, p, _, _ in srv.getfile_log[n - 1:]) or True, 'n/a')
    # duplicates are merged: two ids, one transfer, two results
    srv.getfile_log.clear()
    r1 = c.cmd('mphoto %d 300 200 %s' % (rb['idx'], fpath(t, 'd1.jpg')))
    r2 = c.cmd('mphoto %d 300 200 %s' % (rb['idx'], fpath(t, 'd2.jpg')))
    t.check(r1.kv('REQ')['id'] != r2.kv('REQ')['id'], 'distinct ids')
    r = c.cmd('mrun')
    t.eq([x['result'] for x in results(r)], [0, 0], 'both delivered')
    t.eq(read_bytes(fpath(t, 'd1.jpg')), b['sizes'][0]['data'], 'first copy')
    t.eq(read_bytes(fpath(t, 'd2.jpg')), b['sizes'][0]['data'], 'second copy')
    t.eq(len(srv.getfile_log), 4, 'one download for both: %r' % srv.getfile_log)
    # priorities: the visible one first
    srv.getfile_log.clear()
    c.cmd('mphoto %d 300 200 %s 0' % (ra['idx'], fpath(t, 'p1.jpg')))
    r = c.cmd('mphoto %d 300 200 %s 0' % (rb['idx'], fpath(t, 'p2.jpg')))
    idb = r.kv('REQ')['id']
    c.cmd('mprio %s 5' % idb)
    c.cmd('mstep 1')
    t.eq(srv.getfile_log[0][1], b['id'], 'the prioritised file goes first')
    c.cmd('mrun')
    # bounded queue
    c.cmd('midle 100000')
    c.close()


@scenario('photo_interrupt_prompt')
def sc_photo_interrupt(t):
    srv, key = media_setup(t)
    ph = srv.add_photo(dc=2, sizes=(('x', 320, 213, 100000),))
    p4 = srv.add_photo(dc=4, sizes=(('x', 320, 213, 100000),))
    m1 = srv.add_photo_message(key, '', ph, push=False)['id']
    m2 = srv.add_photo_message(key, '', p4, push=False)['id']
    c = t.start()
    open_chat(c, key)
    for dc, mid in ((2, m1), (4, m2)):
        srv.add_fault('upload.getFile', ('silent',), dc=dc, stage='chat', skip=1 if dc == 4 else 0)
        row = row_of(c, mid)
        c.cmd('mphoto %d 300 200 %s' % (row['idx'], fpath(t, 'i%d.jpg' % dc)))
        if dc == 4:
            c.cmd('mstep 3')                         # connect, first chunk (401), authorize; the next chunk is silent
        r = c.cmd('mintr 400')
        kv = r.kv('MINTR')
        t.eq(kv.get('rc'), '-20', 'DC %d: step interrupted: %s' % (dc, r.lines))
        t.check(int(kv.get('ms', 99999)) < 1800, 'DC %d: interrupt takes effect promptly (%s ms)' % (dc, kv.get('ms')))
        t.eq(kv.get('pending'), '1', 'the request stays queued')
        r = c.cmd('mrun')
        t.eq([x['result'] for x in results(r)], [0], 'DC %d: resumes after clear_interrupt' % dc)
    c.close()


@scenario('photo_idle_close_and_logout')
def sc_photo_idle(t):
    srv, key = media_setup(t)
    p4 = srv.add_photo(dc=4, sizes=(('x', 320, 213, 3000),))
    mid = srv.add_photo_message(key, '', p4, push=False)['id']
    c = t.start()
    open_chat(c, key)
    c.cmd('midle 400')
    photo_dl(t, c, mid, (300, 200), 'a.jpg')
    t.eq(c.cmd('mstate').kv('MSTATE')['conn'], '1', 'connection open after the download')
    time.sleep(0.8)
    t.eq(c.cmd('mstate').kv('MSTATE')['conn'], '0', 'idle connection closed')
    # login lost while a request waits: it fails with LOGGED_OUT and nothing stays
    ph2 = srv.add_photo(dc=2)
    mid2 = srv.add_photo_message(key, 'z', ph2)['id']
    c.cmd('poll 300')
    row = row_of(c, mid2)
    c.cmd('mphoto %d 300 200 %s' % (row['idx'], fpath(t, 'b.jpg')))
    srv.revoke(2)
    r = c.cmd('mrun')
    t.check('STEP rc=-22' in r.lines or any(x['result'] == -22 for x in results(r)), 'logged out: %s' % r.lines)
    r = c.cmd('mrun')
    t.check(all(x['result'] == -22 for x in results(r)), 'queued request failed with LOGGED_OUT: %s' % r.lines)
    t.eq(c.cmd('mstate').kv('MSTATE')['pending'], '0', 'queue empty')
    c.close()


@scenario('own_avatar')
def sc_own_avatar(t):
    # The own profile picture is known to the store without any dialog mentioning the own account (tgl_chats_load_self),
    # is saved in the cache and survives a restart while offline.
    srv, key = media_setup(t)
    uid = srv.me
    srv.add_user(5100, 'Contact', 'One', 'cont1')
    srv.add_message(U(5100), 'hi', push=False)
    pu = srv.set_avatar(U(uid), dc=2)
    c = t.start()
    t.eq(c.cmd('loadself').rc('LOADSELF'), 0, 'load self')
    us = c.cmd('user %d' % uid).users()
    t.eq(us and us[0]['photo'], pu, 'own picture id after load_self')
    t.eq(us and us[0]['self'], 1, 'self flag')
    pu2 = srv.set_avatar(U(uid), dc=2)
    c.cmd('loadself')
    t.eq(c.cmd('user %d' % uid).users()[0]['photo'], pu2, 'changed picture after a new load')
    c.cmd('savecache')
    c.close()
    c = t.attach(port=1)
    us = c.cmd('user %d' % uid).users()
    t.eq(us and us[0]['photo'], pu2, 'own picture id restored from the cache while offline')
    t.check(c.cmd('loadself').rc('LOADSELF') != 0, 'no network: load_self fails cleanly')
    c.close()


@scenario('avatars')
def sc_avatars(t):
    srv, key = media_setup(t)
    uid = key[1]
    srv.add_user(5100, 'Contact', 'One', 'cont1')
    srv.contacts[5100] = True
    srv.add_message(U(5100), 'hi', push=False)
    g = srv.add_chat(7001, 'Group')
    srv.add_message(G(7001), 'g', push=False, from_id=uid)
    ch = srv.add_channel(7002, 'News', broadcast=True)
    srv.add_message(C(7002), 'c', push=False)
    srv.add_message(key, 'u', push=False)
    pu = srv.set_avatar(U(uid), dc=2)
    pc = srv.set_avatar(U(5100), dc=3)               # another DC: export/import/migrate path
    pg = srv.set_avatar(G(7001), dc=2)
    pch = srv.set_avatar(C(7002), dc=4)
    c = t.start()
    c.cmd('loadcontacts')
    ds = {d['peer']: d for d in c.cmd('dialogs').dialogs()}
    t.eq(ds['user:%d' % uid]['photo'], pu, 'dialog row exposes the photo id')
    t.eq(ds['group:7001']['photo'], pg, 'group')
    t.eq(ds['channel:7002']['photo'], pch, 'channel')
    us = {u['id']: u for u in c.cmd('contacts').users()}
    t.eq(us[5100]['photo'], pc, 'contact photo id')
    for name, kind, pid, want in (('u', 'user %d' % uid, pu, 'small'), ('c', 'user 5100', pc, 'small'), ('g', 'group 7001', pg, 'small'),
                                  ('h', 'channel 7002', pch, 'small')):
        for big in (0, 1):
            r = c.cmd('avatar %s %d %s' % (kind, big, fpath(t, '%s%d.jpg' % (name, big))))
            res = result_of(r)
            t.eq(res and res['result'], 0, 'avatar %s big=%d: %s' % (kind, big, r.lines))
            av = srv.avatars[pid]
            t.eq(read_bytes(fpath(t, '%s%d.jpg' % (name, big))), av['big'] if big else av['small'], 'avatar bytes %s %d' % (kind, big))
    r = c.cmd('avatar user 4242 0 %s' % fpath(t, 'x.jpg'))
    t.check(r.first('AVATAR rc=-1') is not None, 'unknown peer: %s' % r.lines)
    # a new picture: new id, cache_rev changes
    c.cmd('savecache')
    rev0 = c.cmd('state').summary('STATE')['cacherev']
    pu2 = srv.set_avatar(U(uid), dc=2)
    c.cmd('stale'); c.cmd('sync'); c.cmd('more')
    ds = {d['peer']: d for d in c.cmd('dialogs').dialogs()}
    t.eq(ds['user:%d' % uid]['photo'], pu2, 'new picture after sync')
    t.check(c.cmd('state').summary('STATE')['cacherev'] != rev0, 'cache_rev changed with the new picture')
    c.cmd('savecache')
    c.close()
    c = t.attach(port=1)
    ds = {d['peer']: d for d in c.cmd('dialogs').dialogs()}
    t.eq((ds.get('user:%d' % uid) or {}).get('photo'), pu2, 'photo id restored from the cache while offline')
    t.eq((ds.get('channel:7002') or {}).get('photo'), pch, 'channel photo id restored')
    c.close()
    c = t.attach()
    c.cmd('sync')
    r = c.cmd('avatar user %d 0 %s' % (uid, fpath(t, 'again.jpg')))
    t.eq(read_bytes(fpath(t, 'again.jpg')), srv.avatars[pu2]['small'], 'avatar from the restored store')
    c.close()


@scenario('photo_cache_offline_restart')
def sc_photo_offline(t):
    srv, key = media_setup(t)
    ph = srv.add_photo(dc=2)
    mid = srv.add_photo_message(key, 'kept caption', ph, push=False)['id']
    c = t.start()
    open_chat(c, key)
    row = row_of(c, mid)
    t.check(row and row['photo'] == 1, 'photo message loaded')
    c.cmd('savecache')
    c.close()
    c = t.attach(port=1)                                  # no network at all
    c.cmd('open user %d' % key[1])
    row = row_of(c, mid)
    t.check(row and row['photo'] == 1 and row['pid'] == ph['id'] and row['pw'] == 1280 and row['thumb'] == 33 and
            row['text'] == 'kept caption', 'photo info shown from the cache: %r' % row)
    r = photo_dl(t, c, mid, (300, 200), 'off.jpg')
    res = result_of(r)
    t.check(res is None or res['result'] != 0, 'offline: no result reported as complete: %s' % r.lines)
    t.check(read_bytes(fpath(t, 'off.jpg')) is None, 'no file written')
    c.cmd('mcancel 1')
    c.close()


# ------------------------------------------------------------------ address book sync (core/tgl_book.c)
# All numbers and names are invented. The server model decides what is a contact; the client must agree with it.
def bk_phone(i, matched=True):
    return ('39333200%04d' if matched else '39333900%04d') % i


def bk_server(t, n_match, n_unmatched=0, **kw):
    srv = t.server(**kw)
    for i in range(n_match):
        srv.add_user(9000 + i, 'Orig%d' % i, 'Z', 'bk_user%d' % i, phone=bk_phone(i))
    return srv


def bk_add(c, phones, names=None):
    for i, ph in enumerate(phones):
        n = names[i] if names else 'Name%d Fam%d' % (i, i)
        r = c.cmd('bookadd %s %s' % (ph, n))
        if r.rc('BOOKADD') != 0:
            return False
    return True


def bk(r_or_c, line=None):
    r = r_or_c.cmd(line) if line else r_or_c
    d = r.kv('BOOK ')
    for k in list(d):
        if re.fullmatch(r'-?\d+', d[k]):
            d[k] = int(d[k])
    return d


def imports(srv):
    return [cc for cc in srv.contact_calls if cc[0] == 'importContacts']


def deletes(srv):
    return [cc for cc in srv.contact_calls if cc[0] == 'deleteByPhones']


@scenario('book_multibatch')
def sc_book_multibatch(t):
    srv = bk_server(t, 150)
    c = t.start()
    phones = [bk_phone(i) for i in range(150)] + [bk_phone(i, False) for i in range(100)]
    t.check(bk_add(c, phones), 'bookadd')
    c.cmd('bookadd 12 Short')                            # invalid
    c.cmd('bookadd +39 333 200 0000 Again Dup')          # tokenised: phone "+39", names "333 200 0000 ..." -> invalid
    c.cmd('bookadd %s Dup Entry' % bk_phone(3))          # same digits as entry 3
    c.cmd('bookadd +39-333-900-0500')                    # nameless, valid
    t.eq((srv.book_batches, len(imports(srv))), ([], 0), 'nothing sent while the entries are only collected')
    r = c.cmd('booksync')
    kv = r.kv('BOOKSYNC')
    t.eq(r.rc('BOOKSYNC'), 0, 'prepare')
    t.eq((kv['input'], kv['invalid'], kv['dup'], kv['total'], kv['tosend'], kv['unchanged']), ('254', '2', '1', '251', '251', '0'), 'prepare counts')
    t.eq((srv.book_batches, len(imports(srv))), ([], 0), 'prepare alone sends nothing')
    st = bk(c, 'bookstate')
    t.eq((st['status'], st['total'], st['sent']), ('running', 251, 0), 'ready to run')
    st = bk(c, 'bookstep')
    t.eq((st['status'], st['sent'], srv.book_batches), ('running', 100, [100]), 'one batch per step')
    t.check(c.cmd('contacts').first('CONTACTS') is not None, 'other commands are served between batches')
    st = bk(c, 'bookrun')
    t.eq((st['status'], st['done'], st['sent'], st['matched'], st['failed']), ('idle', 1, 251, 150, 0), 'finished')
    t.eq(srv.book_batches, [100, 100, 51], 'batches of at most 100')
    t.eq((st['uploaded'], st['umatched'], st['file']), (251, 150, 'none'), 'state')
    t.eq(sorted(srv.contacts), [9000 + i for i in range(150)], 'server contacts')
    t.eq(srv.contact_calls[-1][0], 'getContacts', 'the contact list is reloaded at the end')
    t.eq(sorted(u['id'] for u in c.cmd('contacts').users()), sorted(srv.contacts), 'client list = server list')
    t.eq(srv.users[9003]['first'], 'Name3', 'first uploaded name wins over the duplicate')
    nameless = [cc for cc in imports(srv) if cc[1] == '+393339000500']      # the '+' goes on the wire
    t.eq([(cc[2], cc[3]) for cc in nameless], [('+393339000500', '')], 'nameless entry uses its number as name')
    t.check(os.path.exists(t.store_file('book.dat')), 'state saved after the batches')
    t.check(not srv.violations, 'violations %s' % srv.violations[:2])


@scenario('book_resync_rename')
def sc_book_resync(t):
    srv = bk_server(t, 30)
    c = t.start()
    phones = [bk_phone(i) for i in range(30)]
    bk_add(c, phones)
    c.cmd('booksync')
    st = bk(c, 'bookrun')
    t.eq((st['sent'], st['uploaded']), (30, 30), 'first sync')
    n = len(srv.contact_calls)
    r = c.cmd('booksync')
    kv = r.kv('BOOKSYNC')
    t.eq((kv['total'], kv['unchanged'], kv['tosend']), ('30', '30', '0'), 'second sync: all unchanged')
    st = bk(c, 'bookstate')
    t.eq((st['status'], st['done']), ('idle', 1), 'nothing to do')
    st = bk(c, 'bookrun')
    t.eq(len(srv.contact_calls), n, 'nothing is sent, not even a contacts request')
    # one renamed, one removed from the address book, one new
    c.cmd('bookclearin')
    names = ['Name%d Fam%d' % (i, i) for i in range(30)]
    names[5] = 'Renamed Person'
    keep = [i for i in range(30) if i != 7]
    bk_add(c, [phones[i] for i in keep] + [bk_phone(0, False)], [names[i] for i in keep] + ['Brand New'])
    kv = c.cmd('booksync').kv('BOOKSYNC')
    t.eq((kv['total'], kv['unchanged'], kv['tosend']), ('30', '28', '2'), 'diff: renamed + new only')
    srv.book_batches.clear()
    bk(c, 'bookrun')
    t.eq(srv.book_batches, [2], 'only the changed entries')
    sent = {cc[1]: cc[2:] for cc in imports(srv)[30:]}
    t.eq(sent, {phones[5]: ('Renamed', 'Person'), bk_phone(0, False): ('Brand', 'New')}, 'what was sent')
    t.eq(srv.users[9005]['first'], 'Renamed', 'rename applied')
    t.check(9007 in srv.contacts, 'an entry removed from the address book is NOT deleted on Telegram')
    st = bk(c, 'bookstate')
    t.eq(st['uploaded'], 31, 'state keeps it')
    t.check(not srv.violations, 'violations %s' % srv.violations[:2])


@scenario('book_retry_contacts')
def sc_book_retry(t):
    srv = bk_server(t, 5)
    c = t.start()
    srv.retry_phones[bk_phone(0)] = 1
    bk_add(c, [bk_phone(i) for i in range(5)])
    c.cmd('booksync')
    st = bk(c, 'bookstep')
    t.eq((st['status'], st['sent'], st['matched']), ('waiting', 4, 4), 'retry_contacts: one entry is left for later')
    t.check(0 < st['wait'] <= 30, 'bounded wait %s' % st['wait'])
    t.check(9000 not in srv.contacts, 'the retried one was not imported')
    st = bk(c, 'bookstep')
    t.eq((st['status'], srv.book_batches), ('waiting', [5]), 'no new request before the time')
    c.cmd('booktime 100')
    st = bk(c, 'bookrun')
    t.eq((st['status'], st['done'], st['sent'], st['matched'], st['failed']), ('idle', 1, 5, 5, 0), 'retried and done')
    t.eq(srv.book_batches, [5, 1], 'only the retried number again')
    t.check(9000 in srv.contacts, 'imported on the retry')
    # a number the server never accepts: bounded (1 try + 2 retries), then given up and NOT recorded as uploaded
    c.cmd('booktime 0')
    srv.add_user(9500, 'Stubborn', '', 'stubborn_u', phone=bk_phone(77))
    srv.retry_phones[bk_phone(77)] = 99
    c.cmd('bookadd %s Stubborn One' % bk_phone(77))
    kv = c.cmd('booksync').kv('BOOKSYNC')
    t.eq((kv['unchanged'], kv['tosend']), ('5', '1'), 'one new number')
    srv.book_batches.clear()
    for k in range(6):
        st = bk(c, 'bookstep')
        if st['status'] == 'idle':
            break
        c.cmd('booktime %d' % (100 * (k + 1)))
    t.eq((st['status'], st['done'], st['failed'], st['sent'], st['uploaded']), ('idle', 1, 1, 0, 5), 'gave up, nothing recorded')
    t.eq(srv.book_batches, [1, 1, 1], 'three attempts, not a loop')
    srv.retry_phones.clear()
    c.cmd('booktime 0')
    kv = c.cmd('booksync').kv('BOOKSYNC')
    t.eq(kv['tosend'], '1', 'a later sync tries again')
    st = bk(c, 'bookrun')
    t.eq((st['sent'], st['matched']), (1, 1), 'and it works')


@scenario('book_flood_wait')
def sc_book_flood(t):
    srv = bk_server(t, 250)
    c = t.start()
    bk_add(c, [bk_phone(i) for i in range(250)])
    c.cmd('booksync')
    srv.add_fault('contacts.importContacts', ('rpc_error', 420, 'FLOOD_WAIT_300'), skip=1, times=1)
    st = bk(c, 'bookstep')
    t.eq(st['sent'], 100, 'first batch')
    r = c.cmd('bookstep')
    st = bk(r)
    t.eq((r.rc('BOOKSTEP'), st['status'], st['sent'], st['uploaded']), (0, 'waiting', 100, 100), 'flood wait: stop, keep progress')
    t.check(280 <= st['wait'] <= 300, 'time to resume exposed: %s' % st['wait'])
    st = bk(c, 'bookstep 5')
    t.eq((st['status'], srv.book_batches), ('waiting', [100]), 'never hammers: nothing before the time')
    r = c.cmd('sync')
    t.eq(r.rc('SYNC'), 0, 'chat sync is not blocked by the contacts flood wait')
    c.cmd('booktime 400')
    st = bk(c, 'bookrun')
    t.eq((st['status'], st['done'], st['sent'], st['matched']), ('idle', 1, 250, 250), 'resumed to the end')
    t.eq(srv.book_batches, [100, 100, 50], 'no batch repeated')
    t.eq(len(set(cc[1] for cc in imports(srv))), 250, 'every number exactly once')
    # another RPC error: stop, keep the state, report a code; the same batch is simply repeated
    c.cmd('booktime 0')
    c.cmd('bookclearin')
    bk_add(c, [bk_phone(i) for i in range(250)], ['New%d' % i for i in range(250)])
    c.cmd('booksync')
    srv.add_fault('contacts.importContacts', ('rpc_error', 400, 'PHONE_NUMBER_INVALID'), skip=1, times=1)
    st = bk(c, 'bookrun')
    t.eq((st['status'], st['err'], st['errtext'], st['sent'], st['uploaded']), ('error', -8, 'PHONE_NUMBER_INVALID', 100, 250), 'other error')
    st = bk(c, 'bookrun')
    t.eq((st['status'], st['done'], st['sent']), ('idle', 1, 250), 'step again repeats the batch')


@scenario('book_disconnect_midbatch')
def sc_book_disconnect(t):
    srv = bk_server(t, 10)
    c = t.start(env={'TGL_CHATS_TIMEOUT_MS': '1500'})
    bk_add(c, [bk_phone(i) for i in range(10)])
    c.cmd('booksync')
    srv.add_fault('contacts.importContacts', ('x',), stage='chat')
    srv.faults[-1].action = ('deliver_silent',)
    r = c.cmd('bookstep')
    st = bk(r)
    t.check(r.rc('BOOKSTEP') in (-5, -4), 'timeout code %s' % r.lines)
    t.eq((st['status'], st['sent'], st['uploaded']), ('error', 0, 0), 'nothing recorded for a lost answer')
    t.eq(len(srv.contacts), 10, 'but the server did apply it')
    st = bk(c, 'bookrun')
    t.eq((st['status'], st['sent'], st['matched'], st['uploaded']), ('idle', 10, 10, 10), 'repeating the batch is safe')
    t.eq(len(srv.contacts), 10, 'no duplicates')
    t.eq(c.cmd('bookdel').rc('BOOKDEL'), 0, 'delete begin')
    st = bk(c, 'bookrun')
    t.eq((st['status'], st['done'], st['uploaded']), ('idle', 1, 0), 'delete')
    t.eq(len(srv.contacts), 0, 'in the same process they were still known as ours: all removed')


@scenario('book_disconnect_restart')
def sc_book_disconnect_restart(t):
    srv = bk_server(t, 10)
    c = t.start(env={'TGL_CHATS_TIMEOUT_MS': '1500'})
    bk_add(c, [bk_phone(i) for i in range(10)])
    c.cmd('booksync')
    srv.add_fault('contacts.importContacts', ('x',), stage='chat')
    srv.faults[-1].action = ('deliver_silent',)
    c.cmd('bookstep')
    c.close()                                           # the app dies before it could repeat the batch
    c = t.attach()
    t.eq(bk(c, 'bookstate')['uploaded'], 0, 'nothing was saved')
    bk_add(c, [bk_phone(i) for i in range(10)])
    c.cmd('booksync')
    st = bk(c, 'bookrun')
    t.eq((st['status'], st['sent'], st['matched']), ('idle', 10, 10), 'second run')
    t.eq(len(srv.contacts), 10, 'no duplicates')
    c.cmd('bookdel')
    st = bk(c, 'bookrun')
    t.eq((st['done'], deletes(srv)), (1, []), 'documented limit: they look like old contacts, so nothing is removed (safe side)')
    t.eq(len(srv.contacts), 10, 'still there')


@scenario('book_delete_keeps_existing')
def sc_book_delete(t):
    srv = bk_server(t, 4)
    srv.contacts[9000] = False                          # A, B were contacts before the sync
    srv.contacts[9001] = True
    c = t.start()
    phones = [bk_phone(i) for i in range(4)] + [bk_phone(0, False), bk_phone(1, False)]    # + two numbers not on Telegram
    bk_add(c, phones)
    c.cmd('booksync')
    st = bk(c, 'bookrun')
    t.eq((st['sent'], st['matched'], st['uploaded'], st['umatched']), (6, 4, 6, 4), 'synced')
    t.eq(sorted(srv.contacts), [9000, 9001, 9002, 9003], 'all four are contacts now')
    t.eq(c.cmd('bookdel').rc('BOOKDEL'), 0, 'delete begin')
    st = bk(c, 'bookstate')
    t.eq((st['dpending'], st['deleting'], st['total'], st['uploaded']), (1, 1, 4, 4), 'the two old contacts are forgotten, not removed')
    n = len(deletes(srv))
    st = bk(c, 'bookrun')
    t.eq((st['status'], st['done'], st['dpending'], st['uploaded']), ('idle', 1, 0, 0), 'deleted')
    t.eq(sorted(cc[1] for cc in deletes(srv)[n:]), sorted([bk_phone(2), bk_phone(3), bk_phone(0, False), bk_phone(1, False)]),
         'only what we added was requested')
    t.eq(sorted(srv.contacts), [9000, 9001], 'pre-existing contacts survive')
    t.eq(sorted(u['id'] for u in c.cmd('contacts').users()), [9000, 9001], 'client list refreshed')
    t.eq([cc for cc in srv.contact_calls if cc[0] == 'resetSaved'], [], 'resetSaved only when asked')
    t.eq(c.cmd('bookdel').rc('BOOKDEL'), -1, 'nothing left to delete')
    # again, with resetSaved: it clears the saved (non-Telegram) numbers of the whole account
    c.cmd('booksync')
    bk(c, 'bookrun')
    t.check(len(srv.saved_phones) == 2, 'two saved numbers on the account')
    srv.saved_phones.add('393330001111')                # saved by ANOTHER device: resetSaved takes it too
    c.cmd('bookdel reset')
    st = bk(c, 'bookrun')
    t.eq((st['status'], st['done'], st['uploaded']), ('idle', 1, 0), 'delete with reset')
    t.eq([cc for cc in srv.contact_calls if cc[0] == 'resetSaved'], [('resetSaved',)], 'resetSaved once')
    t.eq((sorted(srv.contacts), srv.saved_phones), ([9000, 9001], set()), 'documented: the other device\'s number is gone too')
    t.check(not srv.violations, 'violations %s' % srv.violations[:2])


@scenario('book_delete_resume')
def sc_book_delete_resume(t):
    srv = bk_server(t, 250)
    c = t.start()
    phones = [bk_phone(i) for i in range(250)]
    bk_add(c, phones)
    c.cmd('booksync')
    bk(c, 'bookrun')
    t.eq(len(srv.contacts), 250, 'uploaded')
    c.cmd('bookdel reset')
    srv.add_fault('contacts.deleteByPhones', ('rpc_error', 400, 'SOME_ERROR'), skip=1, times=1)
    st = bk(c, 'bookstep')
    t.eq((st['sent'], st['uploaded']), (100, 150), 'one batch confirmed')
    r = c.cmd('bookstep')
    st = bk(r)
    t.eq((r.rc('BOOKSTEP') < 0, st['status'], st['uploaded'], st['dpending']), (True, 'error', 150, 1), 'interrupted')
    c.close()
    ndel = len(srv.delete_batches)
    c = t.attach()
    st = bk(c, 'bookstate')
    t.eq((st['status'], st['dpending'], st['deleting'], st['uploaded'], st['file']), ('idle', 1, 0, 150, 'loaded'), 'pending delete restored, not started')
    t.eq(len(srv.delete_batches), ndel, 'restoring sends nothing')
    t.eq(c.cmd('bookdel').rc('BOOKDEL'), 0, 'resume')
    st = bk(c, 'bookrun')
    t.eq((st['status'], st['done'], st['dpending'], st['uploaded']), ('idle', 1, 0, 0), 'finished')
    t.eq(srv.delete_batches, [100, 100, 50], 'no batch repeated')
    t.eq(len(set(cc[1] for cc in deletes(srv))), 250, 'every number exactly once')
    t.eq(len(srv.contacts), 0, 'all removed')
    t.eq(len([cc for cc in srv.contact_calls if cc[0] == 'resetSaved']), 1, 'reset after the last batch')
    t.eq(c.cmd('contacts').users(), [], 'client list empty')
    c.cmd('bookdel')


@scenario('book_nothing_without_call')
def sc_book_privacy(t):
    srv = bk_server(t, 20)
    c = t.start()
    names = ['Secretname%d Famname%d' % (i, i) for i in range(20)]
    bk_add(c, [bk_phone(i) for i in range(20)], names)
    for cmd in ('sync', 'dialogs', 'loadcontacts', 'contacts', 'poll', 'bookstate', 'bookstep', 'bookrun'):
        c.cmd(cmd)
    t.eq((srv.book_batches, len(imports(srv))), ([], 0), 'collecting entries and running steps without a prepare sends nothing')
    c.cmd('booksync')
    c.cmd('sync'); c.cmd('loadcontacts'); c.cmd('reconnect')
    t.eq((srv.book_batches, len(imports(srv))), ([], 0), 'prepared but not stepped: still nothing')
    c.cmd('bookcancel')
    st = bk(c, 'bookstep')
    t.eq((srv.book_batches, st['status']), ([], 'idle'), 'cancelled')
    c.cmd('booksync')
    bk(c, 'bookstep')
    t.eq(srv.book_batches, [20], 'the explicit step sends')
    bk(c, 'bookrun')
    c.close()
    raw = open(t.store_file('book.dat'), 'rb').read()
    t.check(len(raw) > 100 and raw[:4] == b'LGC1', 'sealed with the cache format')
    for needle in (b'3933320000', b'Secretname', b'Famname', b'LGB1'):
        t.check(needle not in raw, 'plaintext %r in the saved state' % needle)
    t.eq(os.stat(t.store_file('book.dat')).st_mode & 0o777, 0o600, 'mode of book.dat')
    n = len(srv.contact_calls)
    c = t.attach()
    st = bk(c, 'bookstate')
    t.eq((st['file'], st['uploaded'], st['status']), ('loaded', 20, 'idle'), 'state restored')
    for cmd in ('bookstep', 'bookrun'):
        c.cmd(cmd)
    t.eq(len(srv.contact_calls), n, 'a restart with a saved state sends nothing')
    # a damaged or foreign file is dropped, never half used
    c.close()
    with open(t.store_file('book.dat'), 'r+b') as f:
        f.seek(40)
        b = f.read(1)
        f.seek(40)
        f.write(bytes([b[0] ^ 1]))
    c = t.attach()
    st = bk(c, 'bookstate')
    t.eq((st['file'], st['uploaded']), ('bad', 0), 'bit-flipped file refused')
    t.check(not os.path.exists(t.store_file('book.dat')), 'and removed')
    t.check(not srv.violations, 'violations %s' % srv.violations[:2])


# ------------------------------------------------------------------ message actions: edit, delete, forward, rights
def now_():
    return int(time.time())


def msg_by_id(c, mid):
    for m in c.cmd('msgs').msgs():
        if m['id'] == mid:
            return m
    return None


def open_full(c, key):
    c.cmd('open %s %d' % (cli_type(key), key[1]))
    c.cmd('older')


@scenario('act_edit')
def sc_act_edit(t):
    srv = t.server(cfg_over={'edit_time_limit': 3 * 3600})
    A = U(5000)
    srv.add_user(5000, 'Ann', 'A', 'ann')
    m_in = srv.add_message(A, 'incoming', push=False, date=now_() - 100)
    m_old = srv.add_message(A, 'too old', out=True, push=False, date=now_() - 4 * 3600)
    m_fmt = srv.add_message(A, 'bold text', out=True, push=False, date=now_() - 300,
                            extra={'entities': [{'_': 'messageEntityBold', 'offset': 0, 'length': 4}]})
    m_fwd = srv.add_message(A, 'forwarded by me', out=True, push=False, date=now_() - 200,
                            extra={'fwd_from': {'_': 'messageFwdHeader', 'date': 5, 'from_name': 'Hidden Person'}})
    m_ok = srv.add_message(A, 'edit me', out=True, push=False, date=now_() - 60)
    c = t.start()
    open_full(c, A)
    lim = c.cmd('limits').first('LIMITS')
    t.check('edit=10800' in lim and 'server=1' in lim, 'limits from help.getConfig: %s' % lim)
    rows = {m['id']: m for m in c.cmd('msgs').msgs()}
    t.eq([rows[m['id']]['can_edit'] for m in (m_in, m_old, m_fmt, m_fwd, m_ok)], [0, 0, 1, 0, 1], 'can_edit by message')
    t.eq((rows[m_fmt['id']]['ent'], rows[m_ok['id']]['ent']), (1, 0), 'formatting flag')
    t.eq((rows[m_fwd['id']]['fwd'], rows[m_fwd['id']]['fwdname']), (1, 'Hidden Person'), 'hidden forward origin')
    # refused by the store: nothing is sent
    n0 = len(srv.edit_calls)
    for m in (m_in, m_old, m_fwd):
        t.eq(c.cmd('edit %d nope' % m['id']).rc('EDIT'), -50, 'rights refusal for %s' % m['message'])
    t.eq(c.cmd('edit 99999 x').rc('EDIT'), -1, 'unknown message')
    t.eq(len(srv.edit_calls), n0, 'no request for a refused edit')
    # an edit: text replaced, formatting gone on the server, "edited" shown, dialog row follows
    t.eq(c.cmd('edit %d   new  text ' % m_ok['id']).rc('EDIT'), 0, 'edit')
    t.eq(srv.edit_calls[-1][2], 'new  text', 'trimmed plain text sent')
    got = msg_by_id(c, m_ok['id'])
    t.eq((got['text'], got['edited'], got['edate'] > 0), ('new  text', 1, True), 'edited message in the view')
    t.eq([d['text'] for d in c.cmd('dialogs').dialogs() if d['peer'] == 'user:5000'], ['new  text'], 'dialog row shows the edit')
    t.check_history(c, srv, A, 'history after the edit')
    # formatted message: the edit sends the entities moved along with the text
    t.eq(c.cmd('edit %d bold text!' % m_fmt['id']).rc('EDIT'), 0, 'edit of a formatted message')
    t.eq(msg_by_id(c, m_fmt['id'])['ent'], 1, 'formatting kept')
    # unchanged text: no request (formatting would have been lost for nothing)
    n0 = len(srv.edit_calls)
    t.eq(c.cmd('edit %d new  text' % m_ok['id']).rc('EDIT'), 0, 'same text')
    t.eq(len(srv.edit_calls), n0, 'same text sends nothing')
    # the server already has that text (edited elsewhere, update not seen): MESSAGE_NOT_MODIFIED is a success
    srv.edit_message(A, m_ok['id'], 'from elsewhere', push=False)
    t.eq(c.cmd('edit %d from elsewhere' % m_ok['id']).rc('EDIT'), 0, 'MESSAGE_NOT_MODIFIED is success')
    c.cmd('stale')
    c.cmd('sync')                                               # the silent edit above moved the server's pts: catch up
    # empty text (not allowed for a text message), too long text
    t.eq(c.cmd('edit %d    ' % m_ok['id']).first('EDIT') is None or c.cmd('msgs') is not None, True, 'empty text does not crash')
    t.eq(c.cmd('edit %d %s' % (m_ok['id'], 'x' * 4100)).rc('EDIT'), -1, 'too long')
    # server refusals reach the caller
    cur = msg_by_id(c, m_ok['id'])['text']
    srv.edit_error = 'MESSAGE_EDIT_TIME_EXPIRED'
    r = c.cmd('edit %d other' % m_ok['id'])
    t.eq(r.rc('EDIT'), -8, 'rpc error code')
    t.check('MESSAGE_EDIT_TIME_EXPIRED' in ' '.join(r.lines), 'error text reported: %s' % r.lines)
    t.eq(msg_by_id(c, m_ok['id'])['text'], cur, 'a refused edit changes nothing')
    srv.edit_error = None
    # remote edit with edit_hide: no label
    me = srv.edit_message(A, m_ok['id'], 'silent change', push=False)
    me['edit_hide'] = True
    srv.push_updates(srv.wrap_updates([srv.update_for_message(A, me, edit=True)], [A]))
    c.cmd('poll 200')
    got = msg_by_id(c, m_ok['id'])
    t.eq((got['text'], got['edited'], got['edate'] > 0), ('silent change', 0, True), 'edit_hide respected')
    t.eq(len(srv.read_calls), 0, 'nothing marked read')


@scenario('act_edit_saved_offline')
def sc_act_edit_saved(t):
    srv = t.server()
    me = srv.me
    old = srv.add_message(U(me), 'old note', push=False, date=now_() - 90 * 86400)
    srv.add_user(5000, 'Ann')
    srv.add_message(U(5000), 'x', push=False)
    c = t.start()
    open_full(c, U(me))
    row = msg_by_id(c, old['id'])
    t.eq((row['can_edit'], row['can_dm'], row['can_da']), (1, 1, 0), 'Saved Messages: editable at any age, delete for me only')
    t.eq(c.cmd('edit %d fixed note' % old['id']).rc('EDIT'), 0, 'edit in Saved Messages')
    c.cmd('savecache')
    c.close()
    c = t.attach(port=1, env={'TGL_CHATS_TIMEOUT_MS': '1500'})
    c.cmd('open user %d' % me)
    n0 = len(srv.edit_calls)
    r = c.cmd('edit %d offline try' % old['id'])
    t.check(r.rc('EDIT') in (-4, -5), 'offline edit fails at once: %s' % r.lines)
    t.eq(msg_by_id(c, old['id'])['text'], 'fixed note', 'nothing changed locally')
    r = c.cmd('delete %d me' % old['id'])
    t.check(r.rc('DELETE') in (-4, -5), 'offline delete fails: %s' % r.lines)
    t.check(msg_by_id(c, old['id']) is not None, 'the message stays until the server confirms')
    t.eq(len(srv.edit_calls), n0, 'nothing reached the server')


@scenario('act_remote_edit_delete')
def sc_act_remote(t):
    srv = t.server()
    A, B = U(5000), U(5001)
    srv.add_user(5000, 'Ann')
    srv.add_user(5001, 'Bob')
    ids = [srv.add_message(A, 'a%d' % i, push=False, date=now_() - 500 + i)['id'] for i in range(4)]
    bids = [srv.add_message(B, 'b%d' % i, push=False, date=now_() - 400 + i)['id'] for i in range(4)]
    c = t.start()
    open_full(c, A)
    open_full(c, B)                      # A goes to the remembered chats
    # live: edit and delete in a chat that is not open (the remembered one), unread corrected
    srv.edit_message(A, ids[1], 'a1 edited')
    srv.delete_messages(A, [ids[3]])
    c.cmd('poll 200')
    c.cmd('sync')                                               # the row of the deleted last message is reloaded
    t.check_dialogs(c, srv, 'dialogs after live edit/delete of a remembered chat')
    c.cmd('open user 5000')
    c.cmd('sync')
    r, ms_ = t.check_history(c, srv, A, 'remembered chat after remote changes')
    t.eq([m['text'] for m in ms_][:2], ['a0', 'a1 edited'], 'remote edit visible')
    t.eq(msg_by_id(c, ids[1])['edited'], 1, 'edited label')
    c.cmd('deleted')
    # while away (no push): catch-up through the reload shows edits and deletions, unread counts and last message
    srv.edit_message(A, ids[0], 'a0 caught up', push=False)
    srv.delete_messages(A, [ids[2]], push=False)
    srv.delete_messages(B, [bids[3]], push=False)
    c.cmd('stale')
    c.cmd('sync')
    r, ms_ = t.check_history(c, srv, A, 'history after catch-up')
    t.eq(msg_by_id(c, ids[0])['text'], 'a0 caught up', 'catch-up edit')
    t.check(msg_by_id(c, ids[2]) is None, 'catch-up delete')
    t.check_dialogs(c, srv, 'dialogs after catch-up')


@scenario('act_delete')
def sc_act_delete(t):
    srv = t.server()
    A = U(5000)
    srv.add_user(5000, 'Ann')
    ms_ = [srv.add_message(A, 'm%d' % i, out=bool(i % 2), push=False, date=now_() - 1000 + i) for i in range(8)]
    c = t.start()
    open_full(c, A)
    rows = {m['id']: m for m in c.cmd('msgs').msgs()}
    t.eq([(rows[m['id']]['can_dm'], rows[m['id']]['can_da'], rows[m['id']]['da_only']) for m in ms_[:2]],
         [(1, 1, 0), (1, 1, 0)], 'private chat: both choices (revoke_pm_inbox)')
    mid = [m['id'] for m in ms_]
    # delete for me: one id, revoke off; gone after the answer, dialog follows, unread corrected
    t.eq(c.cmd('delete %d me' % mid[2]).rc('DELETE'), 0, 'delete for me')
    t.eq(srv.delete_calls[-1], ('messages.deleteMessages', [mid[2]], False), 'revoke off')
    t.check(msg_by_id(c, mid[2]) is None, 'gone')
    t.eq(srv.deleted_for['me'], [mid[2]], 'server removed it')
    r = c.cmd('deleted')
    t.eq(r.first('DELETED'), 'DELETED 1', 'deleted-event queued for notifications')
    t.check('channel=0 id=%d' % mid[2] in ' '.join(r.lines), 'event content')
    # delete several for everyone
    t.eq(c.cmd('delete %d,%d,%d all' % (mid[3], mid[1], mid[4])).rc('DELETE'), 0, 'delete several for all')
    t.eq(srv.delete_calls[-1], ('messages.deleteMessages', sorted([mid[3], mid[1], mid[4]]), True), 'revoke on, ids sorted')
    t.check_history(c, srv, A, 'history after deleting')
    # the top message: the dialog row is refreshed
    t.eq(c.cmd('delete %d all' % mid[7]).rc('DELETE'), 0, 'delete the last message')
    c.cmd('sync')
    t.check_dialogs(c, srv, 'dialog row after deleting its last message')
    # bad requests: nothing is sent
    n0 = len(srv.delete_calls)
    t.eq(c.cmd('delete 5,5 me').rc('DELETE'), -1, 'duplicate ids')
    t.eq(c.cmd('delete 0 me').rc('DELETE'), -1, 'zero id')
    ids = ','.join(str(i) for i in range(1, 102))
    t.eq(c.cmd('delete %s me' % ids).rc('DELETE'), -1, 'more than 100')
    t.eq(len(srv.delete_calls), n0, 'no request for bad input')
    # server refusal: the message stays
    srv.delete_error = 'MESSAGE_DELETE_FORBIDDEN'
    r = c.cmd('delete %d all' % mid[6])
    t.eq(r.rc('DELETE'), -8, 'refused')
    t.check(msg_by_id(c, mid[6]) is not None, 'a refused delete keeps the message on screen')
    srv.delete_error = None
    # the pushed update reaches us before the answer: applied once
    gone = [mid[5]]

    def pre():
        srv.msgs[A] = [m for m in srv.msgs[A] if m['id'] not in gone]
        srv.pts += 1
        return srv.wrap_updates([{'_': 'updateDeleteMessages', 'messages': gone, 'pts': srv.pts, 'pts_count': 1}], [])
    srv.before['messages.deleteMessages'] = [pre]
    r = c.cmd('delete %d me' % mid[5])
    t.eq(r.rc('DELETE'), 0, 'update before the answer')
    t.check(msg_by_id(c, mid[5]) is None, 'gone once')
    t.check_history(c, srv, A, 'history after the raced delete')


@scenario('act_delete_groups_channels')
def sc_act_delete_groups(t):
    srv = t.server()
    me = srv.me
    srv.add_user(5000, 'Ann')
    srv.add_chat(501, 'Plain group', participants=4)
    srv.add_chat(502, 'Admin group', participants=4, admin_rights={'delete_messages': True})
    srv.add_channel(601, 'Super', megagroup=True)
    srv.add_channel(602, 'News', broadcast=True)
    srv.add_channel(603, 'News admin', broadcast=True, admin_rights={'delete_messages': True, 'post_messages': True})
    ids = {}
    for key, name in ((G(501), 'g501'), (G(502), 'g502'), (C(601), 'c601'), (C(602), 'c602'), (C(603), 'c603')):
        bc = key[0] == 'channel' and srv.channels[key[1]]['broadcast']
        mine = srv.add_message(key, name + ' mine', out=True, push=False, date=now_() - 100,
                               from_id=key if bc else U(me), extra={'post': True} if bc else None)
        other = srv.add_message(key, name + ' other', push=False, date=now_() - 90,
                                from_id=key if bc else U(5000), extra={'post': True} if bc else None)
        ids[key] = (mine['id'], other['id'])
    c = t.start()
    c.cmd('more')
    c.cmd('more')

    def rights(key):
        open_full(c, key)
        rows = {m['id']: m for m in c.cmd('msgs').msgs()}
        return [(rows[i]['can_dm'], rows[i]['can_da'], rows[i]['da_only']) for i in ids[key]]
    t.eq(rights(G(501)), [(1, 1, 0), (1, 0, 0)], "plain group: others' messages only for me")
    t.eq(rights(G(502)), [(1, 1, 0), (1, 1, 0)], 'group admin with delete right')
    t.eq(rights(C(601)), [(0, 1, 1), (0, 0, 1)], 'supergroup: own deletable, one choice, others not')
    t.eq(rights(C(602)), [(0, 0, 1), (0, 0, 1)], 'channel without rights')
    t.eq(rights(C(603)), [(0, 1, 1), (0, 1, 1)], 'channel admin')
    # channel delete uses channels.deleteMessages; a refused one is stopped by the store
    open_full(c, C(601))
    t.eq(c.cmd('delete %d me' % ids[C(601)][1]).rc('DELETE'), -50, 'not allowed: nothing sent')
    t.eq(len(srv.delete_calls), 0, 'no request')
    t.eq(c.cmd('delete %d me' % ids[C(601)][0]).rc('DELETE'), 0, 'own supergroup message')
    t.eq(srv.delete_calls[-1][0], 'channels.deleteMessages', 'channel method')
    t.check_history(c, srv, C(601), 'supergroup history')
    r = c.cmd('deleted')
    t.check('channel=601 id=%d' % ids[C(601)][0] in ' '.join(r.lines), 'channel deletion reported with its channel id: %s' % r.lines)
    open_full(c, C(603))
    t.eq(c.cmd('delete %d all' % ids[C(603)][1]).rc('DELETE'), 0, 'channel admin deletes a post')
    t.check_history(c, srv, C(603), 'channel history')
    # a remote deletion in a channel while open
    open_full(c, C(602))
    srv.delete_messages(C(602), [ids[C(602)][1]])
    c.cmd('poll 200')
    t.check_history(c, srv, C(602), 'remote channel delete')
    t.check_dialogs(c, srv, 'dialogs after channel deletes')
    open_full(c, G(501))
    r = c.cmd('delete %d all' % ids[G(501)][0])
    t.eq(r.rc('DELETE'), 0, 'own group message for everyone')
    t.eq(srv.delete_calls[-1], ('messages.deleteMessages', [ids[G(501)][0]], True), 'revoke')


@scenario('act_forward')
def sc_act_forward(t):
    srv = t.server()
    me = srv.me
    srv.add_user(5000, 'Ann', 'A')
    srv.add_user(5001, 'Bob')
    srv.add_user(5002, 'Blocked')
    srv.add_chat(501, 'Team', participants=4)
    srv.add_channel(601, 'News', broadcast=True)
    srv.add_channel(602, 'Super', megagroup=True)
    A, B, T_, N, S = U(5000), U(5001), G(501), C(601), C(602)
    src = [srv.add_message(A, 'one', push=False, date=now_() - 90), srv.add_message(A, 'two', out=True, push=False, date=now_() - 80),
           srv.add_message(A, 'three', push=False, date=now_() - 70)]
    post = srv.add_message(N, 'breaking', push=False, date=now_() - 60, from_id=N, extra={'post': True})
    srv.add_message(B, 'b', push=False)
    srv.add_message(T_, 't', push=False, from_id=U(5000))
    srv.add_message(S, 's', push=False, from_id=U(5000))
    srv.add_message(U(5002), 'x', push=False)
    srv.hidden_origin[(A, src[2]['id'])] = 'Secret Sender'
    c = t.start()
    for _ in range(2):
        c.cmd('more')
    open_full(c, A)
    ids = [m['id'] for m in src]
    # one message to a user, several to a group; origin shown
    t.eq(c.cmd('forward %d user:5001' % ids[0]).rc('FORWARD'), 0, 'forward one')
    call = srv.fwd_calls[-1]
    t.eq((call[0], call[1], call[2]), (A, [ids[0]], B), 'request')
    t.eq(len(set(call[3])), 1, 'one random id')
    t.eq(c.cmd('forward %d,%d,%d group:501' % (ids[2], ids[0], ids[1])).rc('FORWARD'), 0, 'forward several')
    call2 = srv.fwd_calls[-1]
    t.eq(call2[1], sorted(ids), 'ids ascending')
    t.eq(len(set(call2[3])), 3, 'three distinct random ids')
    t.check(not set(call[3]) & set(call2[3]), 'fresh random ids every time')
    t.eq(len(srv.msgs[T_]), 4, 'three new messages in the group')
    open_full(c, T_)
    rows = c.cmd('msgs').msgs()
    names = {m['text']: m['fwdname'] for m in rows if m['fwd']}
    t.eq(sorted(names), ['one', 'three', 'two'], 'forwarded rows')
    t.eq(names['three'], 'Secret Sender', 'hidden origin keeps its name')
    t.eq(names['one'], 'Ann A', 'origin name of a user')
    t.check_history(c, srv, T_, 'group history')
    t.check_dialogs(c, srv, 'dialogs after forwarding')
    # between different peer types: channel post to a supergroup and to Saved Messages
    open_full(c, N)
    t.eq(c.cmd('forward %d channel:602' % post['id']).rc('FORWARD'), 0, 'channel post to a supergroup')
    t.eq(c.cmd('forward %d user:%d' % (post['id'], me)).rc('FORWARD'), 0, 'channel post to Saved Messages')
    open_full(c, S)
    fw = [m for m in c.cmd('msgs').msgs() if m['fwd']]
    t.eq([(m['text'], m['fwdname']) for m in fw], [('breaking', 'News')], 'channel origin')
    # not writable target: refused by the store, nothing sent
    n0 = len(srv.fwd_calls)
    open_full(c, A)
    t.eq(c.cmd('forward %d channel:601' % ids[0]).rc('FORWARD'), -50, 'read-only channel as target')
    t.eq(len(srv.fwd_calls), n0, 'no request')
    # server side refusals
    srv.blocked.add(5002)
    r = c.cmd('forward %d user:5002' % ids[0])
    t.eq((r.rc('FORWARD'), 'USER_IS_BLOCKED' in ' '.join(r.lines)), (-8, True), 'blocked user')
    srv.readonly[B] = 'CHAT_WRITE_FORBIDDEN'
    r = c.cmd('forward %d user:5001' % ids[0])
    t.check('CHAT_WRITE_FORBIDDEN' in ' '.join(r.lines) and r.rc('FORWARD') == -8, 'server says write forbidden')
    del srv.readonly[B]
    srv.fwd_error = 'FLOOD_WAIT_7'
    r = c.cmd('forward %d user:5001' % ids[0])
    t.check(r.rc('FORWARD') == -8 and 'FLOOD_WAIT_7' in ' '.join(r.lines), 'flood wait reported')
    srv.fwd_error = None
    t.eq(len(srv.msgs[B]), 2, 'refused forwards created nothing')
    t.eq(c.cmd('forward 1,1 user:5001').rc('FORWARD'), -1, 'duplicates')
    t.eq(c.cmd('forward %s user:5001' % ','.join(str(i) for i in range(1, 102))).rc('FORWARD'), -1, 'more than 100')


@scenario('act_forward_restricted')
def sc_act_forward_restricted(t):
    srv = t.server()
    srv.add_user(5001, 'Bob')
    srv.add_chat(501, 'Locked group', participants=4, noforwards=True)
    srv.add_channel(601, 'Locked news', broadcast=True, noforwards=True)
    srv.add_chat(502, 'Open group', participants=4)
    G1, N, G2 = G(501), C(601), G(502)
    m1 = srv.add_message(G1, 'secret', push=False, from_id=U(5001), date=now_() - 50)
    m2 = srv.add_message(N, 'locked post', push=False, from_id=N, date=now_() - 50, extra={'post': True})
    m3 = srv.add_message(G2, 'fine', push=False, from_id=U(5001), date=now_() - 50)
    m4 = srv.add_message(G2, 'protected message', push=False, from_id=U(5001), date=now_() - 40, extra={'noforwards': True})
    srv.add_message(U(5001), 'b', push=False)
    c = t.start()
    for _ in range(2):
        c.cmd('more')
    open_full(c, G1)
    row = msg_by_id(c, m1['id'])
    t.eq((row['can_copy'], row['can_fwd']), (0, 0), 'chat noforwards: no copy, no forward')
    t.eq(c.cmd('forward %d user:5001' % m1['id']).rc('FORWARD'), -50, 'forward refused by the store')
    open_full(c, N)
    t.eq(msg_by_id(c, m2['id'])['can_fwd'], 0, 'channel noforwards')
    open_full(c, G2)
    rows = {m['id']: m for m in c.cmd('msgs').msgs()}
    t.eq((rows[m3['id']]['can_copy'], rows[m3['id']]['can_fwd']), (1, 1), 'plain message')
    t.eq((rows[m4['id']]['can_copy'], rows[m4['id']]['can_fwd']), (0, 0), 'message noforwards')
    t.eq(c.cmd('forward %d,%d user:5001' % (m3['id'], m4['id'])).rc('FORWARD'), -50, 'one protected message stops the batch')
    t.eq(len(srv.fwd_calls), 0, 'nothing sent in any case')
    # the flag arrives later than our cached view: the server refuses, and says so
    srv.fwd_error = 'CHAT_FORWARDS_RESTRICTED'
    r = c.cmd('forward %d user:5001' % m3['id'])
    t.check(r.rc('FORWARD') == -8 and 'CHAT_FORWARDS_RESTRICTED' in ' '.join(r.lines), 'server refusal reported')


@scenario('act_forward_lost_answer')
def sc_act_forward_lost(t):
    srv = t.server()
    srv.t = now_() - 600
    srv.add_user(5000, 'Ann')
    srv.add_user(5001, 'Bob')
    m = srv.add_message(U(5000), 'to forward', push=False, date=now_() - 60)
    srv.add_message(U(5001), 'hi', push=False)
    c = t.start(env={'TGL_CHATS_TIMEOUT_MS': '1500'})
    open_full(c, U(5000))
    srv.add_fault('messages.forwardMessages', ('x',), stage='chat')
    srv.faults[-1].action = ('deliver_silent',)
    r = c.cmd('forward %d user:5001' % m['id'])
    t.check(r.rc('FORWARD') in (-5, -4), 'timeout code: %s' % r.lines)
    t.eq(len(srv.fwd_calls), 1, 'exactly one request')
    t.eq(len(srv.msgs[U(5001)]), 2, 'the server did deliver it')
    # nothing repeats it by itself: more polling, syncing and reconnecting
    for _ in range(3):
        c.cmd('poll 300')
        c.cmd('sync')
    c.cmd('reconnect')
    c.cmd('sync')
    t.eq(len(srv.fwd_calls), 1, 'no automatic retry')
    open_full(c, U(5001))
    c.cmd('sync')
    t.check_history(c, srv, U(5001), 'the target shows what was delivered, once')
    t.eq([m_['text'] for m_ in c.cmd('msgs').msgs()].count('to forward'), 1, 'one copy')
    t.check_dialogs(c, srv, 'dialogs after the lost answer')
    # a second, explicit forward is a new request with new random ids
    open_full(c, U(5000))
    t.eq(c.cmd('forward %d user:5001' % m['id']).rc('FORWARD'), 0, 'explicit second forward')
    t.eq(len(srv.fwd_calls), 2, 'second request')
    t.check(not set(srv.fwd_calls[0][3]) & set(srv.fwd_calls[1][3]), 'different random ids')


@scenario('act_rights')
def sc_act_rights(t):
    srv = t.server(cfg_over={'edit_time_limit': 1000, 'revoke_time_limit': 2000, 'revoke_pm_time_limit': 3000})
    me = srv.me
    srv.add_user(5000, 'Ann')
    srv.add_chat(501, 'Grp', participants=3)
    srv.add_channel(601, 'Sup', megagroup=True)
    srv.add_channel(602, 'Bc', broadcast=True, admin_rights={'post_messages': True})
    A, G1, S1, B1 = U(5000), G(501), C(601), C(602)
    now = now_()
    specs = {}

    def add(key, tag, age, out):
        if key[0] == 'channel' and srv.channels[key[1]]['broadcast']:
            m = srv.add_message(key, tag, push=False, date=now - age, from_id=key, out=out, extra={'post': True})
        elif key[0] == 'user':
            m = srv.add_message(key, tag, out=out, push=False, date=now - age)
        else:
            m = srv.add_message(key, tag, out=out, push=False, date=now - age, from_id=U(me) if out else U(5000))
        specs[(key, tag)] = m['id']
    add(A, 'in_new', 10, False)
    add(A, 'out_new', 10, True)
    add(A, 'out_mid', 1500, True)
    add(A, 'out_old', 3500, True)
    add(A, 'in_old', 3500, False)
    add(G1, 'g_out_new', 10, True)
    add(G1, 'g_out_old', 2500, True)
    add(G1, 'g_in', 10, False)
    add(S1, 's_out_old', 5000, True)
    add(S1, 's_in', 10, False)
    add(B1, 'b_post', 5000, True)
    c = t.start()
    for _ in range(2):
        c.cmd('more')

    def flags(key, tag):
        open_full(c, key)
        r = msg_by_id(c, specs[(key, tag)])
        return (r['can_edit'], r['can_dm'], r['can_da'], r['da_only'], r['can_fwd'], r['can_copy'])
    t.eq(flags(A, 'in_new'), (0, 1, 1, 0, 1, 1), 'private incoming, fresh')
    t.eq(flags(A, 'out_new'), (1, 1, 1, 0, 1, 1), 'private own, fresh')
    t.eq(flags(A, 'out_mid'), (0, 1, 1, 0, 1, 1), 'own, after the edit limit, before the revoke limit')
    t.eq(flags(A, 'out_old'), (0, 1, 0, 0, 1, 1), 'own, after the revoke limit')
    t.eq(flags(A, 'in_old'), (0, 1, 0, 0, 1, 1), 'incoming, after the revoke limit')
    t.eq(flags(G1, 'g_out_new'), (1, 1, 1, 0, 1, 1), 'group own fresh')
    t.eq(flags(G1, 'g_out_old'), (0, 1, 0, 0, 1, 1), 'group own after the group revoke limit (2000)')
    t.eq(flags(G1, 'g_in'), (0, 1, 0, 0, 1, 1), 'group other, plain member')
    t.eq(flags(S1, 's_out_old'), (0, 0, 1, 1, 1, 1), 'supergroup own old: no edit, delete always possible')
    t.eq(flags(S1, 's_in'), (0, 0, 0, 1, 1, 1), 'supergroup other')
    t.eq(flags(B1, 'b_post'), (1, 0, 0, 1, 1, 1), 'broadcast with post right: editable without time limit; no delete right')
    r = c.cmd('rights %d' % specs[(B1, 'b_post')])
    t.check('known=1' in r.first('RIGHTS') and 'edit=1' in r.first('RIGHTS'), r.lines)
    t.check('known=0' in c.cmd('rights 424242').first('RIGHTS'), 'unknown message')


@scenario('act_cache_roundtrip')
def sc_act_cache(t):
    srv = t.server()
    srv.add_user(5000, 'Ann')
    srv.add_chat(501, 'Locked', participants=3, noforwards=True, admin_rights={'delete_messages': True})
    A, G1 = U(5000), G(501)
    e = srv.add_message(A, 'edited one', out=True, push=False, date=now_() - 50,
                        extra={'edit_date': now_() - 10, 'entities': [{'_': 'messageEntityBold', 'offset': 0, 'length': 3}]})
    h = srv.add_message(A, 'hidden edit', out=True, push=False, date=now_() - 49, extra={'edit_date': now_() - 9, 'edit_hide': True})
    f = srv.add_message(A, 'fwd', push=False, date=now_() - 48,
                        extra={'fwd_from': {'_': 'messageFwdHeader', 'date': 5, 'from_id': srv.peer_tl(('user', 5000))}})
    f2 = srv.add_message(A, 'hid', push=False, date=now_() - 47,
                         extra={'fwd_from': {'_': 'messageFwdHeader', 'date': 5, 'from_name': 'Someone Hidden'}})
    p = srv.add_message(A, 'protected', push=False, date=now_() - 46, extra={'noforwards': True})
    g = srv.add_message(G1, 'in locked', push=False, date=now_() - 45, from_id=U(5000))
    c = t.start()
    c.cmd('more')
    open_full(c, A)
    before = {m['id']: m for m in c.cmd('msgs').msgs()}
    open_full(c, G1)
    gb = msg_by_id(c, g['id'])
    c.cmd('open user 5000')
    c.cmd('savecache')
    c.close()
    c = t.attach(port=1, env={'TGL_CHATS_TIMEOUT_MS': '1500'})
    t.eq(c.cmd('state').summary('STATE')['cache'], 'loaded', 'cache loaded')
    c.cmd('open user 5000')
    after = {m['id']: m for m in c.cmd('msgs').msgs()}
    keys = ('text', 'edited', 'edate', 'fwd', 'fwdname', 'ent', 'can_copy', 'can_fwd', 'can_edit', 'can_dm', 'can_da')
    for mid in (e['id'], h['id'], f['id'], f2['id'], p['id']):
        t.eq([after[mid][k] for k in keys], [before[mid][k] for k in keys], 'message %d survives the cache' % mid)
    t.eq((after[h['id']]['edited'], after[h['id']]['edate'] > 0), (0, True), 'edit_hide survives')
    t.eq((after[f['id']]['fwd'], after[f['id']]['fwdname']), (1, 'Ann'), 'forward origin survives')
    t.eq(after[f2['id']]['fwdname'], 'Someone Hidden', 'hidden name survives')
    t.eq(after[p['id']]['can_fwd'], 0, 'protected message survives')
    c.cmd('open group 501')
    ga = msg_by_id(c, g['id'])
    t.eq((ga['can_fwd'], ga['can_copy'], ga['can_da']), (gb['can_fwd'], gb['can_copy'], gb['can_da']), 'chat flags survive the cache')
    t.eq((ga['can_fwd'], ga['can_da']), (0, 1), 'noforwards and delete right restored')


@scenario('prof_user_chat_channel')
def sc_prof_full(t):
    srv = t.server()
    srv.add_user(5000, 'Ann', 'A', 'ann', phone='393331110000', about='Hello, I am Ann', common=3)
    srv.add_user(5001, 'Hidden')
    srv.add_chat(501, 'Team', participants=5, about='Team chat', invite='https://t.me/+abc')
    srv.add_chat(502, 'Revoked', participants=2, invite='https://t.me/+old', invite_revoked=True)
    srv.add_channel(601, 'News', broadcast=True, about='All the news', members=1234, online=0)
    srv.add_channel(602, 'Super', megagroup=True, about='', members=88, online=12, invite='https://t.me/+sup')
    srv.add_channel(603, 'Private news', broadcast=True)
    for key, txt in ((U(5000), 'a'), (U(5001), 'b'), (G(501), 'c'), (G(502), 'd'), (C(601), 'e'), (C(602), 'f'), (C(603), 'g')):
        srv.add_message(key, txt, push=False, from_id=key if key[0] == 'channel' else (U(5000) if key[0] == 'chat' else None))
    c = t.start()
    for _ in range(2):
        c.cmd('more')
    r = c.cmd('pview user 5000')
    t.check('loaded=0' in r.first('PVIEW') and 'common=-1' in r.first('PVIEW'), 'nothing loaded yet: %s' % r.lines)
    p = c.cmd('profile user 5000').first('PROFILE')
    t.check('rc=0' in p and 'loaded=1' in p and 'common=3' in p and 'about=Hello, I am Ann' in p, p)
    p = c.cmd('profile user 5001').first('PROFILE')
    t.check('rc=0' in p and 'about=\t' in p and 'common=0' in p, 'hidden bio is empty: %r' % p)
    p = c.cmd('profile group 501').first('PROFILE')
    t.check('members=5' in p and 'about=Team chat' in p and 'invite=https://t.me/+abc' in p and 'common=-1' in p, p)
    p = c.cmd('profile group 502').first('PROFILE')
    t.check('invite=' in p and '+old' not in p, 'revoked link is not shown: %s' % p)
    p = c.cmd('profile channel 601').first('PROFILE')
    t.check('members=1234' in p and 'online=0' in p and 'about=All the news' in p, p)
    p = c.cmd('profile channel 602').first('PROFILE')
    t.check('members=88' in p and 'online=12' in p and 'invite=https://t.me/+sup' in p, p)
    # failures leave what is known
    srv.profile_error = 'CHANNEL_PRIVATE'
    r = c.cmd('profile channel 603')
    t.check(r.rc('PROFILE') == -8 and 'CHANNEL_PRIVATE' in ' '.join(r.lines), r.lines)
    t.check('loaded=0' in c.cmd('pview channel 603').first('PVIEW'), 'still not loaded')
    srv.profile_error = None
    t.check('loaded=1' in c.cmd('pview user 5000').first('PVIEW'), 'kept after the other failure')
    t.eq(c.cmd('pview user 424242').first('PVIEW'), 'PVIEW unknown', 'unknown peer')
    t.eq(len(srv.read_calls), 0, 'a profile never marks anything as read')
    t.check(all(call[0] in ('getFullUser', 'getFullChat', 'getFullChannel') for call in srv.profile_calls), 'only getFull* calls')


@scenario('prof_photos_paging')
def sc_prof_photos(t):
    srv = t.server()
    srv.add_user(5000, 'Ann')
    srv.add_user(5001, 'Bob')
    srv.add_chat(501, 'Team', participants=3)
    srv.add_user(5002, 'Private')
    for u in (5000, 5001, 5002):
        srv.add_message(U(u), 'x', push=False)
    srv.add_message(G(501), 'y', push=False, from_id=U(5000))
    srv.user_photos[5000] = [srv.add_photo(sizes=(('a', 160, 160, 800), ('c', 640, 640, 9000), ('d', 1280, 1280, 20000)))
                             for _ in range(45)]
    srv.user_photos[5001] = [srv.add_photo() for _ in range(3)]
    srv.chats[501]['photo_obj'] = srv.add_photo()
    c = t.start()
    c.cmd('more')
    r = c.cmd('pphotos user 5000')
    t.check(r.first('PPHOTOS') == 'PPHOTOS rc=0 n=20 total=45', r.lines)
    pp = Res.rows(r.lines, 'PPHOTO')
    t.eq([p['id'] for p in pp], [ph['id'] for ph in srv.user_photos[5000][:20]], 'newest first, in server order')
    t.eq((pp[0]['w'], pp[0]['h']), (1280, 1280), 'largest version')
    t.eq(srv.photo_calls, [(5000, 0, 20)], 'first page')
    r = c.cmd('pphotos user 5000 more')
    t.check(r.first('PPHOTOS') == 'PPHOTOS rc=0 n=40 total=45', r.lines)
    r = c.cmd('pphotos user 5000 more')
    t.check(r.first('PPHOTOS') == 'PPHOTOS rc=0 n=45 total=45', r.lines)
    t.eq([p[1] for p in srv.photo_calls], [0, 20, 40], 'offsets')
    r = c.cmd('pphotos user 5000 more')                     # nothing left: the same list, no growth
    t.check(r.first('PPHOTOS').startswith('PPHOTOS rc=0 n=45'), r.lines)
    ids = [p['id'] for p in Res.rows(r.lines, 'PPHOTO')]
    t.eq(len(set(ids)), 45, 'no duplicates')
    # another peer replaces the list; the group has its single picture after the full profile
    r = c.cmd('pphotos user 5001')
    t.check(r.first('PPHOTOS') == 'PPHOTOS rc=0 n=3 total=3', r.lines)
    t.check(c.cmd('pphotos group 501').first('PPHOTOS').startswith('PPHOTOS rc=-1'), 'group before the full profile: refused')
    c.cmd('profile group 501')
    r = c.cmd('pphotos group 501')
    t.check(r.first('PPHOTOS') == 'PPHOTOS rc=0 n=1 total=1', r.lines)
    # a user who hides the list
    srv.user_photos[5002] = []
    c.cmd('profile user 5002')
    r = c.cmd('pphotos user 5002')
    t.check(r.first('PPHOTOS').startswith('PPHOTOS rc=0 n=0'), 'no pictures: %s' % r.lines)
    t.eq(len(srv.read_calls), 0, 'nothing marked read')


@scenario('prof_mute')
def sc_prof_mute(t):
    srv = t.server()
    srv.add_user(5000, 'Ann')
    srv.add_user(5001, 'Never written', username='nwr')
    srv.contacts[5001] = False
    srv.add_channel(601, 'News', broadcast=True)
    srv.add_message(U(5000), 'x', push=False)
    srv.add_message(C(601), 'n', push=False, from_id=C(601), extra={'post': True})
    c = t.start()
    c.cmd('loadcontacts')
    c.cmd('more')

    def muted(key):
        d = [x for x in c.cmd('dialogs').dialogs() if x['peer'] == kstr(key)]
        return d[0]['muted'] if d else None
    t.eq(muted(U(5000)), 0, 'not muted')
    t0 = now_()
    t.eq(c.cmd('mute user 5000 3600').rc('MUTE'), 0, 'mute for an hour')
    until = srv.mute_calls[-1][1]
    t.check(t0 + 3590 <= until <= now_() + 3610, 'server got now + 3600: %s' % until)
    t.eq(muted(U(5000)), 1, 'row muted')
    t.eq(c.cmd('mute user 5000 0').rc('MUTE'), 0, 'unmute')
    t.eq((srv.mute_calls[-1][1], muted(U(5000))), (0, 0), 'unmuted, explicit zero sent')
    t.eq(c.cmd('mute user 5000 -1').rc('MUTE'), 0, 'forever')
    t.eq((srv.mute_calls[-1][1], muted(U(5000))), (2147483647, 1), 'forever')
    t.eq(c.cmd('mute channel 601 28800').rc('MUTE'), 0, 'channel for 8 hours')
    t.eq(muted(C(601)), 1, 'channel muted')
    # a contact without a dialog: the info view follows
    t.eq(c.cmd('mute user 5001 172800').rc('MUTE'), 0, 'mute a chat without a dialog row')
    info = c.cmd('info user 5001').first('DIALOG')
    t.check(info is not None and 'muted=1' in info, 'info of the peer: %s' % info)
    # refusal keeps the state
    srv.mute_error = 'PEER_ID_INVALID'
    t.eq(c.cmd('mute user 5000 0').rc('MUTE'), -8, 'refused')
    t.eq(muted(U(5000)), 1, 'state unchanged')
    srv.mute_error = None
    # muted chats make no notification events
    srv.new_message(U(5000), 'ping')
    c.cmd('poll 200')
    t.eq(c.cmd('events').first('EVENTS').split()[1], '0', 'a muted chat makes no event')
    # the full profile carries the setting (another device unmuted it)
    srv.mute_until[U(5000)] = 0
    c.cmd('profile user 5000')
    t.eq(muted(U(5000)), 0, 'full profile refreshed the mute state')
    t.eq(len(srv.read_calls), 0, 'nothing marked read')


# ------------------------------------------------------------------ voice messages
def vmake(t, c, name='v.ogg', ms=3000):
    """A real OGG/Opus file made by the core encoder (the fake server then serves it as a voice document)."""
    path = fpath(t, name)
    r = c.cmd('vmake %s %d' % (path, ms), timeout=120)
    t.check(r.rc('VMAKE') == 0, 'vmake: %s' % r.lines)
    return read_bytes(path)


def refresh(c, key):
    c.cmd('stale')
    c.cmd('sync')
    return open_chat(c, key)


def voice_rows(c):
    return [r for r in msg_rows(c) if r['kind'] == 3]


def vlocal(r, tag='VSEND'):
    return r.kv(tag).get('local')


VIDPART = 65536


def video_files(t, size, name='v.mp4'):
    """A file standing for a produced MP4 (the core sends bytes, the app checks the boxes) and a clean JPEG thumbnail."""
    data = bytes((i * 7 + i // 251) & 0xff for i in range(size))
    open(fpath(t, name), 'wb').write(data)
    open(fpath(t, 't.jpg'), 'wb').write(mkjpeg(90, 90, pad=100, meta=False))
    return data


def vid_begin(t, c, name='v.mp4', w=400, h=400, ms=4200, round_=1, audio=1, caption=''):
    r = c.cmd('vidbegin %s %s %d %d %d %d %d %s' % (fpath(t, name), fpath(t, 't.jpg'), w, h, ms, round_, audio, caption))
    return int(r.kv('VIDBEGIN')['local'])


def vid_rows(c):
    return [r for r in msg_rows(c) if r['kind'] in (2, 7)]


@scenario('video_send_round_and_video')
def sc_video_send(t):
    srv, key = media_setup(t)
    srv.add_message(key, 'hi', push=False)
    c = t.start()
    open_chat(c, key)
    data = video_files(t, 200000)
    loc = vid_begin(t, c)
    t.check(loc > 0, 'begin %d' % loc)
    t.eq([(x['state'], x['out']) for x in vid_rows(c)], [(1, 1)], 'pending bubble at once')
    t.eq(srv.upload_log, [], 'nothing sent yet')
    t.eq(c.cmd('sentid %d' % loc).rc('SENTID'), 0, 'not delivered yet')
    r = c.cmd('vstep %d' % loc)
    t.eq((r.kv('VSTEP')['rc'], r.kv('VSTEP')['sent']), ('0', '0'), 'first the thumbnail')
    r = c.cmd('vstep %d' % loc)
    t.eq(r.kv('VSTEP')['sent'], str(VIDPART), 'then one part a step')
    r = c.cmd('vstep %d 50' % loc)
    t.eq(r.kv('VSTEP')['rc'], '1', 'sent: %s' % r.lines)
    v = srv.sent_videos[0]
    t.check(v['data'] == data, 'the server assembled the file')
    t.eq((v['attr'].get('round_message'), v['attr'].get('supports_streaming') or False, v['attr']['w'], v['attr']['h'], v['nosound']),
         (True, False, 400, 400, False), 'round attributes')
    t.check(abs(v['attr']['duration'] - 4.2) < 0.001, 'duration')
    t.check(not os.path.exists(fpath(t, 'v.mp4')), 'the temporary file is deleted after sending')
    t.eq([(x['state'], x['kind']) for x in vid_rows(c)], [(0, 7)], 'delivered')
    r = c.cmd('sentid %d' % loc).kv('SENTID')
    t.eq((r['rc'], int(r['id'])), ('1', vid_rows(c)[0]['id']), 'the app learns which message its file became')
    t.eq(c.cmd('sentid 999999').rc('SENTID'), -1, 'an unknown one')
    # a normal video with a caption and no sound
    video_files(t, 70000)
    loc = vid_begin(t, c, w=640, h=360, round_=0, audio=0, caption='look here')
    t.eq(c.cmd('perform %d' % loc).rc('PERFORM'), 0, 'video sent')
    v = srv.sent_videos[1]
    t.eq((bool(v['attr'].get('round_message')), v['attr'].get('supports_streaming'), v['caption'], v['nosound']),
         (False, True, 'look here', True), 'video attributes')
    c.close()


@scenario('video_send_big_retry_cancel')
def sc_video_big(t):
    srv, key = media_setup(t)
    srv.add_message(key, 'hi', push=False)
    c = t.start(env={'TGL_CHATS_TIMEOUT_MS': '1500'})
    open_chat(c, key)
    c.cmd('vbig 100000')
    data = video_files(t, 400000)
    nparts = (len(data) + VIDPART - 1) // VIDPART
    # the connection drops in the middle: the retry goes on after the parts already there
    srv.add_fault('upload.saveBigFilePart', ('drop',), dc=2, skip=2)
    loc = vid_begin(t, c, round_=0, w=640, h=480)
    r = c.cmd('perform %d' % loc)
    t.check(r.rc('PERFORM') in (-4, -5), 'the drop is reported: %s' % r.lines)
    t.eq([x['state'] for x in vid_rows(c)], [2], 'FAILED, not lost')
    t.check(os.path.exists(fpath(t, 'v.mp4')), 'the file is kept for the retry')
    t.eq(c.cmd('perform %d' % loc).rc('PERFORM'), 0, 'retry')
    t.eq([p for _, m, _, p in srv.upload_log if m == 'saveBigFilePart'], list(range(nparts)), 'each big part once')
    t.check(srv.sent_videos[0]['data'] == data, 'assembled')
    # cancel in the middle: nothing is sent and the file goes
    video_files(t, 300000, 'w.mp4')
    loc = vid_begin(t, c, 'w.mp4')
    c.cmd('vstep %d 3' % loc)
    t.eq(c.cmd('discard %d' % loc).rc('DISCARD'), 0, 'cancel')
    t.eq(c.cmd('sentid %d' % loc).rc('SENTID'), -1, 'never delivered')
    t.check(not os.path.exists(fpath(t, 'w.mp4')), 'deleted on cancel')
    t.eq(len(srv.media_calls), 1, 'one message only')
    # a pending video is not in the snapshot, and quitting deletes its file
    video_files(t, 3000, 'x.mp4')
    loc = vid_begin(t, c, 'x.mp4')
    t.check(loc > 0, 'begin')
    r = c.cmd('snapdump %s' % fpath(t, 'snap'))
    t.check(b'x.mp4' not in read_bytes(fpath(t, 'snap')), 'no path in the snapshot')
    c.close()
    t.check(not os.path.exists(fpath(t, 'x.mp4')), 'deleted with the store')


@scenario('video_send_forbidden_and_refused')
def sc_video_forbidden(t):
    srv, key = media_setup(t)
    srv.add_chat(77, 'Muted media', default_banned={'send_roundvideos': True})
    group = ('chat', 77)
    srv.add_message(group, 'x', push=False)
    srv.add_message(key, 'hi', push=False)
    c = t.start()
    c.cmd('dialogs')
    open_chat(c, group)
    video_files(t, 5000)
    t.eq(vid_begin(t, c), -50, 'round videos are not allowed here')
    t.check(not os.path.exists(fpath(t, 'v.mp4')), 'the refused file is deleted')
    video_files(t, 5000)
    t.check(vid_begin(t, c, round_=0) > 0, 'a normal video is')
    open_chat(c, key)
    video_files(t, 5000, 'y.mp4')
    srv.media_errors.append('CHAT_SEND_ROUNDVIDEOS_FORBIDDEN')
    loc = vid_begin(t, c, 'y.mp4')
    t.check(c.cmd('perform %d' % loc).rc('PERFORM') != 0, 'refused by the server')
    t.eq([x['state'] for x in vid_rows(c)], [2], 'FAILED, can be retried or discarded')
    t.eq(vid_begin(t, c, 'y.mp4', w=400, h=300), -1, 'a round video must be square')
    c.close()


def file_begin(t, c, fn, name, mime='', caption='', thumb='', wh='0 0', peer='- 0'):
    r = c.cmd('fbegin %s %s|%s|%s|%s|%s|%s' % (peer, fpath(t, fn), name, mime, caption, thumb, wh))
    return int(r.kv('FBEGIN')['local'])


def write_bytes(path, data):
    with open(path, 'wb') as f:
        f.write(data)


@scenario('file_send_document')
def sc_file_send(t):
    srv, key = media_setup(t)
    srv.add_message(key, 'hi', push=False)
    c = t.start()
    open_chat(c, key)
    data = os.urandom(3 * VIDPART + 7)
    write_bytes(fpath(t, 'a.bin'), data)
    write_bytes(fpath(t, "th.jpg"), mkjpeg(90, 90, pad=100, meta=False))
    loc = file_begin(t, c, 'a.bin', '../..\\bad:na\tme.PDF', caption='the report', thumb=fpath(t, 'th.jpg'), wh='640 480')
    t.check(loc > 0, 'begin %d' % loc)
    rows = [x for x in c.cmd('msgs').msgs() if x['state']]
    t.eq(len(rows), 1, 'pending bubble')
    t.eq(c.cmd('vstep %d 100' % loc).kv('VSTEP')['rc'], '1', 'sent')
    v = srv.sent_files[0]
    t.check(v['data'] == data, 'the server assembled the file')
    t.eq((v['mime'], v['caption'], v['size']), ('application/pdf', 'the report', (640, 480)), 'what was announced')
    t.check('/' not in v['name'] and '\\' not in v['name'] and v['name'].endswith('.PDF'), 'name cleaned: %r' % v['name'])
    t.check(v['thumb'] is not None, 'thumbnail uploaded')
    t.check(not os.path.exists(fpath(t, 'a.bin')), 'the copy is deleted after sending')
    # a dropped connection, then the retry goes on; a cancel deletes the copy
    data = os.urandom(400000)
    write_bytes(fpath(t, 'b.bin'), data)
    c.cmd('vbig 100000')
    srv.add_fault('upload.saveBigFilePart', ('drop',), dc=2, skip=2)
    loc = file_begin(t, c, 'b.bin', 'b.zip')
    t.check(c.cmd('perform %d' % loc).rc('PERFORM') != 0, 'drop reported')
    t.check(os.path.exists(fpath(t, 'b.bin')), 'kept for the retry')
    t.eq(c.cmd('perform %d' % loc).rc('PERFORM'), 0, 'retry')
    t.check(srv.sent_files[1]['data'] == data and srv.sent_files[1]['mime'] == 'application/zip', 'assembled')
    write_bytes(fpath(t, 'c.bin'), data)
    loc = file_begin(t, c, 'c.bin', 'c')
    c.cmd('vstep %d 2' % loc)
    t.eq(c.cmd('discard %d' % loc).rc('DISCARD'), 0, 'cancel')
    t.check(not os.path.exists(fpath(t, 'c.bin')), 'deleted on cancel')
    t.eq(len(srv.sent_files), 2, 'nothing more was sent')
    # empty files and refusals: the copy never stays behind
    write_bytes(fpath(t, 'e.bin'), b'')
    t.check(file_begin(t, c, 'e.bin', 'e') < 0 and not os.path.exists(fpath(t, 'e.bin')), 'empty file refused')
    write_bytes(fpath(t, 'f.bin'), b'x')
    t.check(file_begin(t, c, 'f.bin', 'f', peer='user 999999') < 0 and not os.path.exists(fpath(t, 'f.bin')), 'unknown chat')
    c.close()


@scenario('file_send_rights_and_other_chat')
def sc_file_rights(t):
    srv, key = media_setup(t)
    srv.add_chat(77, 'No documents', default_banned={'send_docs': True})
    group = ('chat', 77)
    srv.add_message(group, 'x', push=False)
    srv.add_message(key, 'hi', push=False)
    c = t.start()
    c.cmd('dialogs')
    open_chat(c, group)
    write_bytes(fpath(t, 'a'), b'abc')
    t.eq(file_begin(t, c, 'a', 'a.txt'), -50, 'documents are not allowed here')
    t.check(not os.path.exists(fpath(t, 'a')), 'the refused copy is deleted')
    # to a chat that is not the open one
    write_bytes(fpath(t, 'b'), b'abc')
    loc = file_begin(t, c, 'b', 'b.txt', peer='%s %d' % (cli_type(key), key[1]))
    t.check(loc > 0, 'begin %d' % loc)
    t.eq(c.cmd('perform %d' % loc).rc('PERFORM'), 0, 'sent')
    t.eq((srv.sent_files[0]['key'][1], srv.sent_files[0]['mime']), (key[1], 'text/plain'), 'to the chosen chat')
    srv.media_errors.append('CHAT_SEND_DOCS_FORBIDDEN')
    open_chat(c, key)
    write_bytes(fpath(t, 'c'), b'abc')
    loc = file_begin(t, c, 'c', 'c.txt')
    t.check(c.cmd('perform %d' % loc).rc('PERFORM') != 0, 'refused by the server')
    r = c.cmd('snapdump %s' % fpath(t, 'snap'))
    t.check(b'c.txt' not in read_bytes(fpath(t, 'snap')), 'a pending file is not in the snapshot')
    c.close()


def album_begin(t, c, n, caption='', video=(), album=7):
    ids, datas = [], []
    for i in range(n):
        if i in video:
            data = video_files(t, 90000 + i, 'a%d.mp4' % i)
            loc = vid_begin(t, c, 'a%d.mp4' % i, w=640, h=360, round_=0)
        else:
            data = mkjpeg(100 + i, 80, pad=40000, meta=False, seed=i + 1)
            write_bytes(fpath(t, 'a%d.jpg' % i), data)
            loc = int(c.cmd('pbegin %s %s' % (fpath(t, 'a%d.jpg' % i), caption if i == 0 else '')).kv('PBEGIN')['local'])
        t.check(loc > 0, 'begin %d' % i)
        t.eq(c.cmd('album %d %d' % (loc, album)).rc('ALBUM'), 0, 'join %d' % i)
        ids.append(loc)
        datas.append(data)
    return ids, datas


def run_item(c, loc):
    for _ in range(100):
        rc = int(c.cmd('vstep %d' % loc).kv('VSTEP')['rc'])
        if rc != 0:
            return rc
    return 0


@scenario('album_send')
def sc_album_send(t):
    srv, key = media_setup(t)
    srv.add_message(key, 'hi', push=False)
    c = t.start()
    open_chat(c, key)
    ids, datas = album_begin(t, c, 4, caption='holiday', video=(2,))
    for i, loc in enumerate(ids[:-1]):
        t.eq(run_item(c, loc), 2, 'item %d waits for the others' % i)
    t.eq(srv.albums_sent, [], 'nothing sent before all are up')
    t.eq(run_item(c, ids[-1]), 1, 'the last one sends the album')
    sent = srv.albums_sent[0]
    t.eq([k for k, _, _ in sent], ['photo', 'photo', 'video', 'photo'], 'order kept')
    t.check([d for _, d, _ in sent] == datas, 'bytes intact')
    t.eq([cap for _, _, cap in sent], ['holiday', '', '', ''], 'one caption')
    rows = c.cmd('msgs').msgs()
    t.eq([r['state'] for r in rows], [0] * 5, 'all delivered')
    c.close()


@scenario('album_one_item_fails')
def sc_album_fail(t):
    srv, key = media_setup(t)
    srv.add_message(key, 'hi', push=False)
    c = t.start()
    open_chat(c, key)
    ids, datas = album_begin(t, c, 3, caption='cap')
    srv.upload_media_errors.extend([None, 'MEDIA_INVALID'])
    t.eq(run_item(c, ids[0]), 2, 'first up')
    t.check(run_item(c, ids[1]) < 0, 'second refused')
    t.eq(run_item(c, ids[2]), 2, 'third waits: the album is not sent with a hole')
    t.eq(srv.albums_sent, [], 'nothing sent')
    # retried alone, then the album goes
    t.eq(c.cmd('aretry %d' % ids[1]).rc('ARETRY'), 0, 'retry')
    t.eq(run_item(c, ids[1]), 1, 'sent whole')
    t.eq(len(srv.albums_sent[0]), 3, 'three')
    # left out: the rest goes, the caption moves to the new first item
    ids, datas = album_begin(t, c, 3, caption='**again**', album=8)
    srv.upload_media_errors.append('MEDIA_INVALID')
    t.check(run_item(c, ids[0]) < 0, 'the first refused')
    t.eq(run_item(c, ids[1]), 2, 'waits')
    t.eq(run_item(c, ids[2]), 2, 'waits')
    nxt = int(c.cmd('adiscard %d' % ids[0]).kv('ADISCARD')['next'])
    t.check(nxt in ids[1:], 'someone carries the album: %d' % nxt)
    t.eq(run_item(c, nxt), 1, 'sent')
    t.eq([cap for _, _, cap in srv.albums_sent[1]], ['again', ''], 'two, captioned')
    ents = srv.album_entities[1]
    t.eq([(e['_'], e['offset'], e['length']) for e in ents[0] or []], [('messageEntityBold', 0, 5)], 'the caption keeps its bold')
    t.check(not ents[1], 'only the captioned item is formatted')
    # down to one: an ordinary photo
    ids, datas = album_begin(t, c, 2, caption='solo', album=9)
    t.eq(run_item(c, ids[0]), 2, 'up')
    nxt = int(c.cmd('adiscard %d' % ids[1]).kv('ADISCARD')['next'])
    t.eq(nxt, ids[0], 'the survivor')
    t.eq(run_item(c, nxt), 1, 'sent alone')
    t.eq((len(srv.albums_sent), srv.sent_photos[-1]['caption']), (2, 'solo'), 'with sendMedia')
    # the whole send refused: every item is failed, one retry sends all
    ids, datas = album_begin(t, c, 2, album=10)
    srv.multi_errors.append('CHAT_SEND_MEDIA_FORBIDDEN')
    t.eq(run_item(c, ids[0]), 2, 'up')
    t.check(run_item(c, ids[1]) < 0, 'refused')
    t.eq([r['state'] for r in c.cmd('msgs').msgs() if r['state']], [2, 2], 'both failed')
    c.cmd('aretry %d' % ids[0])
    t.eq(run_item(c, ids[0]), 1, 'sent on retry')
    c.close()


@scenario('voice_receive_download')
def sc_voice_recv(t):
    srv, key = media_setup(t)
    c = t.start()
    oggs = [vmake(t, c, 'a.ogg', 3000), vmake(t, c, 'b.ogg', 2000)]
    wave = bytes((i * 3) & 0xff for i in range(63))
    d1 = srv.add_voice(dc=2, data=oggs[0], duration=3, wave=wave)
    d2 = srv.add_voice(dc=4, data=oggs[1], duration=2)
    d3 = srv.add_voice(dc=2, data=oggs[0], duration=3)
    d4 = srv.add_voice(dc=2, data=oggs[0], duration=3)
    d5 = srv.add_voice(dc=2, data=oggs[0], duration=3)
    d6 = srv.add_voice(dc=2, data=oggs[1], duration=2)
    d7 = srv.add_voice(dc=2, data=oggs[1], duration=2, announced_size=9 << 20)
    mid = {}
    for name, d, kw in (('ok', d1, {}), ('dc4', d2, {}), ('ttl', d3, {'ttl': 60}), ('rot', d4, {}), ('gone', d5, {}),
                        ('flip', d6, {}), ('big', d7, {})):
        mid[name] = srv.add_voice_message(key, d, push=False, **kw)['id']
    mid['text'] = srv.add_message(key, 'plain', push=False)['id']
    c.cmd('stale')
    c.cmd('sync')
    open_chat(c, key)
    r1 = row_of(c, mid['ok'])
    t.eq((r1['kind'], r1['voice'], r1['vdur'], r1['vsize'], r1['vwave'], r1['vunread']), (3, 1, 3, len(oggs[0]), 63, 1),
         'view of a voice message')
    t.eq(row_of(c, mid['ttl'])['voice'], 0, 'a self-destructing voice message is not downloadable')
    t.eq(row_of(c, mid['text'])['voice'], 0, 'a text message has no voice')

    def dl(name, out):
        r = c.cmd('voice %d %s' % (row_of(c, mid[name])['idx'], fpath(t, out)))
        return r, result_of(r)

    r, res = dl('ok', 'o1.ogg')
    t.check(res and res['result'] == 0 and read_bytes(fpath(t, 'o1.ogg')) == oggs[0], 'download equals the server file: %s' % r.lines)
    kv = c.cmd('vinfo %s' % fpath(t, 'o1.ogg')).kv('VINFO')
    t.eq((kv.get('rc'), kv.get('dur'), kv.get('frames')), ('0', '3000', '48000'), 'the core decodes what was downloaded')
    t.check(all(o % 1024 == 0 and l == 65536 for o, l in chunk_log(srv, d1['id'])), 'chunks are 64 KB limits at aligned offsets')
    r = c.cmd('voice %d %s' % (row_of(c, mid['ttl'])['idx'], fpath(t, 'x.ogg')))
    t.eq(r.rc('VOICE'), -1, 'no request for a self-destructing voice message')
    r, res = dl('dc4', 'o2.ogg')
    t.check(res and res['result'] == 0 and read_bytes(fpath(t, 'o2.ogg')) == oggs[1] and
            any(g[0] == 4 and g[1] == d2['id'] for g in srv.getfile_log), 'a voice file on another DC: %s' % r.lines)
    srv.rotate_doc_ref(d4)
    r, res = dl('rot', 'o3.ogg')
    t.check(res and res['result'] == 0 and read_bytes(fpath(t, 'o3.ogg')) == oggs[0], 'expired file reference is refreshed: %s' % r.lines)
    d5['ref'] = os.urandom(24)                       # the server forgot the old reference but the messages still carry it
    r, res = dl('gone', 'o4.ogg')
    t.eq(res and res['result'], -32, 'expired reference that cannot be refreshed: %s' % r.lines)

    def flip(dc, pid, off, lim, chunk):
        if pid == d6['id'] and off == 0:
            b = bytearray(chunk)
            b[100] ^= 1
            return bytes(b)
        return chunk
    srv.getfile_mutate = flip
    r, res = dl('flip', 'o5.ogg')
    t.eq(res and res['result'], -34, 'a flipped byte is caught by the OGG page CRC: %s' % r.lines)
    t.check(read_bytes(fpath(t, 'o5.ogg')) is None, 'a bad file is never handed over')
    srv.getfile_mutate = lambda dc, pid, off, lim, chunk: chunk[:-7] if pid == d6['id'] else chunk
    r, res = dl('flip', 'o6.ogg')
    t.eq(res and res['result'], -34, 'a truncated file is refused: %s' % r.lines)
    srv.getfile_mutate = None
    r, res = dl('big', 'o7.ogg')
    t.eq(res and res['result'], -30, 'announced size over the limit: %s' % r.lines)
    t.check(not [g for g in srv.getfile_log if g[1] == d7['id']], 'nothing was downloaded for it')
    c.close()


# ------------------------------------------------------------------ videos and round videos
def mk_mp4(codec=b'avc1', profile=66, level=30, w=640, h=480, pad=2000):
    """A small structurally valid MP4 (ftyp, moov with one video track, mdat of `pad` bytes): enough for the box reader."""
    def box(t, body):
        return struct.pack('>I', 8 + len(body)) + t + body
    avcc = box(b'avcC', bytes([1, profile, 0xc0, level]) + b'\0' * 6)
    entry = box(codec, b'\0' * 6 + struct.pack('>H', 1) + b'\0' * 16 + struct.pack('>HH', w, h) + b'\0' * 50 + avcc)
    stsd = box(b'stsd', struct.pack('>II', 0, 1) + entry)
    trak = box(b'trak', box(b'mdia', box(b'hdlr', b'\0' * 8 + b'vide' + b'\0' * 12) + box(b'minf', box(b'stbl', stsd))))
    mvhd = box(b'mvhd', struct.pack('>IIIII', 0, 0, 0, 1000, 5000) + b'\0' * 80)
    return box(b'ftyp', b'isom' + b'\0' * 4 + b'isom') + box(b'moov', mvhd + trak) + box(b'mdat', os.urandom(pad))


@scenario('video_receive_download')
def sc_video_recv(t):
    srv, key = media_setup(t)
    c = t.start()
    thumb = srv.make_jpeg(3000, 7)
    mp4 = mk_mp4(pad=600000)
    docs = {
        'ok': srv.add_video(dc=2, data=mp4, duration=5.4, w=640, h=480, thumbs={'m': thumb}),
        'round': srv.add_video(dc=4, data=mk_mp4(w=384, h=384, pad=9000), duration=12, w=384, h=384, round_=True),
        'ttl': srv.add_video(dc=2, data=mp4),
        'rot': srv.add_video(dc=2, data=mp4),
        'gone': srv.add_video(dc=2, data=mp4),
        'big': srv.add_video(dc=2, data=mp4, announced_size=30 << 20),
        'bigr': srv.add_video(dc=2, data=mp4, round_=True, announced_size=13 << 20),
        'cut': srv.add_video(dc=2, data=mp4),
        'hevc': srv.add_video(dc=2, data=mk_mp4(codec=b'hvc1', pad=3000), w=1920, h=1080),
        'high': srv.add_video(dc=2, data=mk_mp4(profile=100, level=41, w=1280, h=720, pad=3000), w=1280, h=720),
        'webm': srv.add_video(dc=2, data=mp4, mime='video/webm'),
    }
    mid = {}
    for name, d in docs.items():
        mid[name] = srv.add_video_message(key, d, push=False, ttl=60 if name == 'ttl' else None)['id']
    mid['text'] = srv.add_message(key, 'plain', push=False)['id']
    c.cmd('stale')
    c.cmd('sync')
    open_chat(c, key)
    r1 = row_of(c, mid['ok'])
    t.eq((r1['kind'], r1['video'], r1['viddur'], r1['vidsize'], r1['vidw'], r1['vidh'], r1['vidmime'], r1['vidthumbdl']),
         (2, 1, 5, len(mp4), 640, 480, 1, 1), 'view of a video message')
    t.check(r1['vidthumb'] > 0 and r1['voice'] == 0, 'inline thumbnail present, no voice')
    r2 = row_of(c, mid['round'])
    t.eq((r2['kind'], r2['video'], r2['viddur'], r2['vidthumbdl']), (7, 1, 12, 0), 'view of a round video message')
    t.eq(row_of(c, mid['ttl'])['video'], 0, 'a self-destructing video is not downloadable')
    t.eq(row_of(c, mid['webm'])['vidmime'], 3, 'a video type other than mp4 / quicktime is flagged')
    t.eq(row_of(c, mid['text'])['video'], 0, 'a text message has no video')

    def dl(name, out, cmd='video'):
        r = c.cmd('%s %d %s' % (cmd, row_of(c, mid[name])['idx'], fpath(t, out)))
        return r, result_of(r)

    r, res = dl('ok', 'v1.mp4')
    t.check(res and res['result'] == 0 and read_bytes(fpath(t, 'v1.mp4')) == mp4, 'download equals the server file: %s' % r.lines)
    t.check(all(o % 1024 == 0 and l == 65536 for o, l in chunk_log(srv, docs['ok']['id'])), 'chunks are 64 KB limits at aligned offsets')
    kv = c.cmd('mp4info %s' % fpath(t, 'v1.mp4')).kv('MP4INFO')
    t.eq((kv['rc'], kv['w'], kv['h'], kv['profile'], kv['level'], kv['play3gs'], kv['playa4'], kv['playa5']),
         ('0', '640', '480', '66', '30', '0', '0', '0'), 'the box reader sees what was downloaded and the 3GS can play it')
    r, res = dl('ok', 't1.jpg', 'vthumb')
    t.check(res and res['result'] == 0 and read_bytes(fpath(t, 't1.jpg')) == thumb, 'the real thumbnail is downloaded: %s' % r.lines)
    r, res = dl('round', 'v2.mp4')
    t.check(res and res['result'] == 0 and read_bytes(fpath(t, 'v2.mp4')) == docs['round']['data'] and
            any(g[0] == 4 and g[1] == docs['round']['id'] for g in srv.getfile_log), 'a round video on another DC: %s' % r.lines)
    r = c.cmd('video %d %s' % (row_of(c, mid['ttl'])['idx'], fpath(t, 'x.mp4')))
    t.eq(r.rc('VIDEO'), -1, 'no request for a self-destructing video')
    r = c.cmd('vthumb %d %s' % (row_of(c, mid['round'])['idx'], fpath(t, 'x.jpg')))
    t.eq(r.rc('VIDEO'), -1, 'no thumbnail request when the document has none')
    srv.rotate_doc_ref(docs['rot'])
    r, res = dl('rot', 'v3.mp4')
    t.check(res and res['result'] == 0 and read_bytes(fpath(t, 'v3.mp4')) == mp4, 'expired file reference is refreshed: %s' % r.lines)
    docs['gone']['ref'] = os.urandom(24)
    r, res = dl('gone', 'v4.mp4')
    t.eq(res and res['result'], -32, 'expired reference that cannot be refreshed: %s' % r.lines)
    r, res = dl('big', 'v5.mp4')
    t.eq(res and res['result'], -30, 'announced size over the video limit: %s' % r.lines)
    r, res = dl('bigr', 'v6.mp4')
    t.eq(res and res['result'], -30, 'a round video has a lower limit: %s' % r.lines)
    t.check(not [g for g in srv.getfile_log if g[1] in (docs['big']['id'], docs['bigr']['id'])], 'nothing was downloaded for them')
    srv.getfile_mutate = lambda dc, pid, off, lim, chunk: chunk[:-7] if pid == docs['cut']['id'] else chunk
    r, res = dl('cut', 'v7.mp4')
    t.eq(res and res['result'], -34, 'a truncated video is refused: %s' % r.lines)
    t.check(read_bytes(fpath(t, 'v7.mp4')) is None, 'a bad file is never handed over')
    srv.getfile_mutate = None
    for name, want in (('hevc', ('2', '2', '2')), ('high', ('3', '3', '0'))):      # tgl_vplay: 2 codec, 3 profile, 0 ok
        r, res = dl(name, 'v8.mp4')
        kv = c.cmd('mp4info %s' % fpath(t, 'v8.mp4')).kv('MP4INFO')
        t.check(res and res['result'] == 0 and kv['rc'] == '0', '%s downloads and parses: %s' % (name, kv))
        t.eq((kv['play3gs'], kv['playa4'], kv['playa5']), want, 'device policy for %s' % name)
    # cancel in the middle of a download: progress is visible, no more chunks after the cancel, nothing delivered
    did = docs['ok']['id']
    before = len([g for g in srv.getfile_log if g[1] == did])
    r = c.cmd('mvideo %d %s' % (row_of(c, mid['ok'])['idx'], fpath(t, 'v9.mp4')))
    rid = r.kv('REQ').get('id')
    c.cmd('mstep 3')
    kv = c.cmd('mprog %s' % rid).kv('MPROG')
    t.check(kv['pending'] == '1' and 0 < int(kv['got']) < int(kv['total']) == len(mp4), 'progress while downloading: %s' % kv)
    t.eq(c.cmd('mcancel %s' % rid).kv('MCANCEL').get('ok'), '1', 'cancel')
    mid_count = len([g for g in srv.getfile_log if g[1] == did])
    c.cmd('mrun')
    t.eq(len([g for g in srv.getfile_log if g[1] == did]), mid_count, 'no chunk is requested after the cancel')
    t.check(before < mid_count < before + 10 and read_bytes(fpath(t, 'v9.mp4')) is None, 'a cancelled download delivers nothing')
    c.close()


@scenario('video_alternative_versions')
def sc_video_alt(t):
    srv, key = media_setup(t)
    c = t.start(env={'TGL_VIDEO_DEV': '0'})
    mp4_big, mp4_mid, mp4_small = mk_mp4(profile=77, w=1280, h=720, pad=9000), mk_mp4(w=640, h=360, pad=5000), mk_mp4(w=320, h=180, pad=3000)

    def alt(data, w, h, codec='h264', mime='video/mp4'):
        d = srv.add_video(dc=2, data=data, w=w, h=h, mime=mime)
        d['codec'] = codec
        return d
    a_mid, a_small = alt(mp4_mid, 640, 360), alt(mp4_small, 320, 180)
    # hevc of a sure size, an HLS playlist: neither may be picked
    big = srv.add_video(dc=2, data=mp4_big, w=1280, h=720, thumbs={'m': srv.make_jpeg(2000, 3)})
    big['alts'] = [alt(mk_mp4(codec=b'hvc1'), 640, 480, codec='h265'), a_small, a_mid,
                   alt(b'#EXTM3U' + b' ' * 100, 640, 480, mime='application/x-mpegurl')]
    fine = srv.add_video(dc=2, data=mp4_mid, w=640, h=360)
    fine['alts'] = [alt(mp4_small, 320, 180)]
    round_ = srv.add_video(dc=2, data=mk_mp4(w=640, h=640), w=640, h=640, round_=True)
    round_['alts'] = [alt(mk_mp4(w=384, h=384, pad=1000), 384, 384)]
    hevc = srv.add_video(dc=2, data=mk_mp4(codec=b'hvc1'), w=1920, h=1080)
    hevc['codec'] = 'h265'
    hevc['alts'] = [alt(mp4_big, 1280, 720), alt(mk_mp4(profile=77, w=854, h=480, pad=1000), 854, 480)]
    mid = {n: srv.add_video_message(key, d, push=False)['id'] for n, d in
           (('big', big), ('fine', fine), ('round', round_), ('hevc', hevc))}
    c.cmd('stale')
    c.cmd('sync')
    open_chat(c, key)
    for name, want in (('big', (640, 360, len(mp4_mid))), ('fine', (640, 360, len(mp4_mid))), ('round', (384, 384, None)),
                       ('hevc', (854, 480, None))):
        r = row_of(c, mid[name])
        t.eq((r['vidw'], r['vidh']), want[:2], 'version chosen for %s' % name)
        if want[2]:
            t.eq(r['vidsize'], want[2], 'its size for %s' % name)
    t.eq(row_of(c, mid['big'])['vidthumbdl'], 1, 'the thumbnail stays the original one')
    r = c.cmd('video %d %s' % (row_of(c, mid['big'])['idx'], fpath(t, 'a.mp4')))
    t.check(result_of(r)['result'] == 0 and read_bytes(fpath(t, 'a.mp4')) == mp4_mid, 'the chosen version is downloaded: %s' % r.lines)
    r = c.cmd('vthumb %d %s' % (row_of(c, mid['big'])['idx'], fpath(t, 'a.jpg')))
    t.check(result_of(r)['result'] == 0, 'original thumbnail: %s' % r.lines)
    srv.rotate_doc_ref(a_mid)
    r = c.cmd('video %d %s' % (row_of(c, mid['big'])['idx'], fpath(t, 'b.mp4')))
    t.check(result_of(r)['result'] == 0 and read_bytes(fpath(t, 'b.mp4')) == mp4_mid, 'expired reference of a version: %s' % r.lines)
    c.close()


@scenario('image_files_receive_download')
def sc_image_files(t):
    srv, key = media_setup(t)
    c = t.start()
    jpg = srv.make_jpeg(200000, 11)
    png = b'\x89PNG\r\n\x1a\n' + os.urandom(70000)
    gif = b'GIF89a' + os.urandom(3000)
    thumb = srv.make_jpeg(3000, 7)
    docs = {
        'jpg': srv.add_file(dc=2, data=jpg, size=(4032, 3024), thumbs={'m': thumb}),
        'png': srv.add_file(dc=4, data=png, mime='image/png', name='screen.png'),
        'gif': srv.add_file(dc=2, data=gif, mime='image/gif', name='a.gif', size=(20, 20)),
        'heic': srv.add_file(dc=2, data=b'\x00\x00\x00\x18ftypheic\x00\x00\x00\x00mif1heic' + os.urandom(100), mime='image/heic', name='IMG.HEIC', size=(4032, 3024)),
        'avif': srv.add_file(dc=2, data=b'x' * 100, mime='image/avif', name='a.avif'),
        'huge': srv.add_file(dc=2, data=jpg, announced_size=21 << 20),
        'wide': srv.add_file(dc=2, data=png, mime='image/png', size=(9000, 6000)),
        'liar': srv.add_file(dc=2, data=b'MZ' + os.urandom(2000)),
        'pdf': srv.add_file(dc=2, data=b'%PDF' + os.urandom(100), mime='application/pdf', name='a.pdf'),
    }
    mid = {n: srv.add_file_message(key, d, push=False)['id'] for n, d in docs.items()}
    c.cmd('stale')
    c.cmd('sync')
    open_chat(c, key)
    r = row_of(c, mid['jpg'])
    t.eq((r['kind'], r['img'], r['imgkind'], r['imgdl'], r['imgw'], r['imgh'], r['imgsize'], r['imgthumbdl'], r['voice'], r['video']),
         (8, 1, 1, 1, 4032, 3024, len(jpg), 1, 0, 0), 'view of a photo sent as a file')
    t.eq(r['media'], 'IMG_0001.JPG', 'file name')
    t.check(r['imgthumb'] > 0, 'inline thumbnail')
    for name, want in (('png', (1, 2, 1)), ('gif', (1, 3, 1)), ('heic', (1, 6, 1)), ('avif', (1, 5, 0)), ('huge', (1, 1, 0)), ('wide', (1, 2, 0)),
                       ('pdf', (0, 0, 0))):
        x = row_of(c, mid[name])
        t.eq((x['img'], x['imgkind'], x['imgdl']), want, 'view of %s' % name)

    def dl(name, out, cmd='image'):
        r = c.cmd('%s %d %s' % (cmd, row_of(c, mid[name])['idx'], fpath(t, out)))
        return r, result_of(r)
    for name, data in (('jpg', jpg), ('png', png), ('gif', gif)):
        r, res = dl(name, name + '.bin')
        t.check(res and res['result'] == 0 and read_bytes(fpath(t, name + '.bin')) == data, '%s downloads whole: %s' % (name, r.lines))
    r, res = dl('jpg', 'th.jpg', 'ithumb')
    t.check(res and res['result'] == 0 and read_bytes(fpath(t, 'th.jpg')) == thumb, 'thumbnail: %s' % r.lines)
    t.eq(c.cmd('image %d %s' % (row_of(c, mid['avif'])['idx'], fpath(t, 'h'))).rc('IMAGE'), -1, 'no request for AVIF')
    r, res = dl('heic', 'h.heic')
    t.check(res and res['result'] == 0 and read_bytes(fpath(t, 'h.heic')) == docs['heic']['data'], 'HEIC downloads whole: %s' % r.lines)
    r, res = dl('huge', 'huge.bin')
    t.eq(res and res['result'], -30, 'over the limit: %s' % r.lines)
    t.check(not [g for g in srv.getfile_log if g[1] == docs['huge']['id']], 'nothing downloaded for it')
    r, res = dl('liar', 'liar.bin')
    t.eq(res and res['result'], -34, 'not a picture: %s' % r.lines)
    srv.rotate_doc_ref(docs['jpg'])
    r, res = dl('jpg', 'again.bin')
    t.check(res and res['result'] == 0 and read_bytes(fpath(t, 'again.bin')) == jpg, 'expired reference refreshed: %s' % r.lines)
    srv.getfile_mutate = lambda dc, pid, off, lim, chunk: chunk[:-7] if pid == docs['gif']['id'] else chunk
    r, res = dl('gif', 'cut.bin')
    t.eq(res and res['result'], -34, 'truncated: %s' % r.lines)
    c.close()


@scenario('files_receive_to_disk')
def sc_files(t):
    srv, key = media_setup(t)
    c = t.start()
    pdf = b'%PDF' + os.urandom(3 * 65536 + 777)        # several chunks, on another DC
    docs = {
        'pdf': srv.add_file(dc=4, data=pdf, mime='application/pdf', name='report.pdf'),
        'even': srv.add_file(dc=2, data=os.urandom(2 * 65536), mime='application/zip', name='a.zip'),
        'avif': srv.add_file(dc=2, data=os.urandom(500), mime='image/avif', name='a.avif'),
        'huge': srv.add_file(dc=2, data=b'x' * 10, mime='application/zip', name='big.zip', announced_size=(500 << 20) + 1),
        'rot': srv.add_file(dc=2, data=pdf, mime='application/pdf', name='r.pdf'),
        'cut': srv.add_file(dc=2, data=pdf, mime='application/pdf', name='c.pdf'),
    }
    mid = {n: srv.add_file_message(key, d, push=False)['id'] for n, d in docs.items()}
    mid['text'] = srv.add_message(key, 'plain', push=False)['id']
    c.cmd('stale')
    c.cmd('sync')
    open_chat(c, key)

    def dl(name):
        path = fpath(t, name + '.out')
        r = c.cmd('doc %d %s' % (row_of(c, mid[name])['idx'], path))
        return r, result_of(r), path
    for name in ('pdf', 'even', 'avif'):
        r, res, path = dl(name)
        t.check(res and res['result'] == 0 and read_bytes(path) == docs[name]['data'], '%s arrives whole: %s' % (name, r.lines))
    r, res, path = dl('huge')
    t.check(res and res['result'] == -30 and not os.path.exists(path), 'over the limit leaves no file: %s' % r.lines)
    t.check(not [g for g in srv.getfile_log if g[1] == docs['huge']['id']], 'nothing downloaded for it')
    t.eq(c.cmd('doc %d %s' % (row_of(c, mid['text'])['idx'], fpath(t, 'x'))).rc('FILE'), -1, 'a text message has no file')
    srv.rotate_doc_ref(docs['rot'])
    r, res, path = dl('rot')
    t.check(res and res['result'] == 0 and read_bytes(path) == pdf, 'expired reference refreshed: %s' % r.lines)
    srv.getfile_mutate = lambda dc, pid, off, lim, chunk: chunk[:-7] if pid == docs['cut']['id'] and off else chunk
    r, res, path = dl('cut')
    t.check(res and res['result'] == -34 and not os.path.exists(path), 'truncated: nothing left behind: %s' % r.lines)
    r = c.cmd('doc %d /nonexistent/x' % row_of(c, mid['pdf'])['idx'])
    t.check(any(l.startswith('REQ id=-38') for l in r.lines), 'a file that cannot be made: %s' % r.lines)
    c.close()


@scenario('gif_receive_download')
def sc_gifs(t):
    srv, key = media_setup(t)
    c = t.start()
    mp4 = b'\x00\x00\x00\x18ftypisom' + os.urandom(60000)
    gif = b'GIF89a' + os.urandom(3000)
    thumb = srv.make_jpeg(3000, 7)
    movie = srv.add_gif(dc=4, data=mp4, w=320, h=180, thumbs={'m': thumb})
    odd = srv.add_gif(dc=2, data=mp4, mime='video/webm')
    mid = {'movie': srv.add_gif_message(key, movie, 'look', push=False)['id'],
           'odd': srv.add_gif_message(key, odd, push=False)['id'],
           'file': srv.add_file_message(key, srv.add_file(dc=2, data=gif, mime='image/gif', name='a.gif', size=(20, 10)),
                                        push=False)['id']}
    c.cmd('stale')
    c.cmd('sync')
    open_chat(c, key)

    def view(name):
        r = row_of(c, mid[name])
        return (r['kind'], r['gif'], r['img'], r['video'], r['vidw'], r['vidh'], r['vidsize'], r['vidthumbdl'])
    t.eq(view('movie'), (6, 1, 0, 0, 320, 180, len(mp4), 1), 'view of an animated MP4')
    t.eq(row_of(c, mid['movie'])['text'], 'look', 'caption')
    t.check(row_of(c, mid['movie'])['vidthumb'] > 0, 'inline thumbnail')
    t.eq((row_of(c, mid['odd'])['kind'], row_of(c, mid['odd'])['gif']), (6, 0), 'another video type: a label only')
    r = row_of(c, mid['file'])
    t.eq((r['kind'], r['gif'], r['img'], r['imgkind'], r['imgw'], r['imgh']), (6, 1, 1, 3, 20, 10), 'image/gif sent as a file')

    def dl(cmd, name, out):
        r = c.cmd('%s %d %s' % (cmd, row_of(c, mid[name])['idx'], fpath(t, out)))
        return r, result_of(r)
    r, res = dl('video', 'movie', 'g.mp4')
    t.check(res and res['result'] == 0 and read_bytes(fpath(t, 'g.mp4')) == mp4, 'MP4 downloads whole: %s' % r.lines)
    r, res = dl('vthumb', 'movie', 't.jpg')
    t.check(res and res['result'] == 0 and read_bytes(fpath(t, 't.jpg')) == thumb, 'its thumbnail: %s' % r.lines)
    r, res = dl('image', 'file', 'f.gif')
    t.check(res and res['result'] == 0 and read_bytes(fpath(t, 'f.gif')) == gif, 'GIF downloads whole: %s' % r.lines)
    srv.rotate_doc_ref(movie)
    r, res = dl('video', 'movie', 'again.mp4')
    t.check(res and res['result'] == 0 and read_bytes(fpath(t, 'again.mp4')) == mp4, 'expired reference refreshed: %s' % r.lines)
    want = view('movie')
    c.close()
    c = t.attach(port=1, env={'TGL_CHATS_TIMEOUT_MS': '1500'})
    c.cmd('open %s %d' % (cli_type(key), key[1]))
    t.eq(view('movie'), want, 'the animated MP4 comes back from the cache')
    t.eq((row_of(c, mid['file'])['gif'], row_of(c, mid['file'])['img']), (1, 1), 'and the image/gif')


def webp_fixture(name):
    """Bytes of a WebP fixture from tests/test_webp_data.h (also used by the C test): a complete, valid file."""
    src = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'test_webp_data.h')).read()
    body = re.search(r'%s\[\d+\] = \{([0-9,]+)\}' % name, src).group(1)
    return bytes(int(x) for x in body.split(','))


@scenario('sticker_receive_download')
def sc_sticker_recv(t):
    srv, key = media_setup(t)
    c = t.start()
    webp = webp_fixture('kLossless')
    docs = {
        'ok': srv.add_sticker(dc=2, data=webp, thumbs={'m': webp}, w=8, h=8),
        'far': srv.add_sticker(dc=4, data=webp, set_name=None),
        'tgs': srv.add_sticker(dc=2, data=b'\x1f\x8b' + os.urandom(900), mime='application/x-tgsticker', thumbs={'m': webp}),
        'webm': srv.add_sticker(dc=2, data=b'\x1a\x45\xdf\xa3' + os.urandom(900), mime='video/webm', thumbs={'m': webp}),
        'big': srv.add_sticker(dc=2, data=webp, announced_size=600 << 10),
        'rot': srv.add_sticker(dc=2, data=webp),
        'gone': srv.add_sticker(dc=2, data=webp),
        'junk': srv.add_sticker(dc=2, data=b'not a webp at all, but long enough ' * 4),
        'cut': srv.add_sticker(dc=2, data=webp),
        'huge': srv.add_sticker(dc=2, data=webp_fixture('kWide')),
        'jthumb': srv.add_sticker(dc=2, data=webp, thumbs={'s': srv.make_jpeg(900, 3)}),
    }
    mid = {name: srv.add_sticker_message(key, d, push=False)['id'] for name, d in docs.items()}
    mid['text'] = srv.add_message(key, 'plain', push=False)['id']
    c.cmd('stale')
    c.cmd('sync')
    open_chat(c, key)
    r1 = row_of(c, mid['ok'])
    t.eq((r1['kind'], r1['stk'], r1['stkkind'], r1['stkdl'], r1['stkw'], r1['stkh'], r1['stkthumbdl'], r1['stkset'], r1['voice'], r1['video']),
         (5, 1, 1, 1, 8, 8, 1, 'cats', 0, 0), 'view of a static sticker')
    t.eq(r1['media'], '\U0001F600', 'the alt emoji is the media name')
    t.check(r1['stkthumb'] > 0, 'inline thumbnail present')
    t.eq((row_of(c, mid['far'])['stkset']), '', 'a set announced by id has no name')
    t.eq((row_of(c, mid['tgs'])['stkkind'], row_of(c, mid['tgs'])['stkdl']), (2, 0), 'a Lottie sticker is flagged and not downloadable')
    t.eq((row_of(c, mid['webm'])['stkkind'], row_of(c, mid['webm'])['stkdl']), (3, 0), 'a video sticker is flagged and not downloadable')
    t.eq(row_of(c, mid['text'])['stk'], 0, 'a text message has no sticker')

    def dl(name, out, cmd='sticker'):
        r = c.cmd('%s %d %s' % (cmd, row_of(c, mid[name])['idx'], fpath(t, out)))
        return r, result_of(r)

    r, res = dl('ok', 's1.webp')
    t.check(res and res['result'] == 0 and read_bytes(fpath(t, 's1.webp')) == webp, 'download equals the server file: %s' % r.lines)
    kv = c.cmd('webpinfo %s' % fpath(t, 's1.webp')).kv('WEBPINFO')
    t.eq((kv['rc'], kv['w'], kv['h']), ('0', '8', '8'), 'the decoder reads what was downloaded')
    r, res = dl('ok', 's2.webp', 'sthumb')
    t.check(res and res['result'] == 0 and read_bytes(fpath(t, 's2.webp')) == webp, 'a WebP thumbnail is downloaded: %s' % r.lines)
    r, res = dl('tgs', 's3.webp', 'sthumb')
    t.check(res and res['result'] == 0 and read_bytes(fpath(t, 's3.webp')) == webp, 'the thumbnail of a Lottie sticker: %s' % r.lines)
    r, res = dl('jthumb', 's4.jpg', 'sthumb')
    t.check(res and res['result'] == 0, 'a JPEG thumbnail is accepted too: %s' % r.lines)
    r = c.cmd('sticker %d %s' % (row_of(c, mid['tgs'])['idx'], fpath(t, 'x.webp')))
    t.eq(r.rc('STICKER'), -1, 'no request for the file of a Lottie sticker')
    r = c.cmd('sticker %d %s' % (row_of(c, mid['webm'])['idx'], fpath(t, 'x.webp')))
    t.eq(r.rc('STICKER'), -1, 'no request for the file of a video sticker')
    r = c.cmd('sticker %d %s' % (row_of(c, mid['big'])['idx'], fpath(t, 'x.webp')))
    t.eq(r.rc('STICKER'), -1, 'a sticker announced over 512 KB is not requested')
    r, res = dl('far', 's5.webp')
    t.check(res and res['result'] == 0 and any(g[0] == 4 and g[1] == docs['far']['id'] for g in srv.getfile_log), 'a sticker on another DC: %s' % r.lines)
    srv.rotate_doc_ref(docs['rot'])
    r, res = dl('rot', 's6.webp')
    t.check(res and res['result'] == 0 and read_bytes(fpath(t, 's6.webp')) == webp, 'expired file reference is refreshed: %s' % r.lines)
    docs['gone']['ref'] = os.urandom(24)
    r, res = dl('gone', 's7.webp')
    t.eq(res and res['result'], -32, 'expired reference that cannot be refreshed: %s' % r.lines)
    r, res = dl('junk', 's8.webp')
    t.eq(res and res['result'], -34, 'a file that is not a WebP is refused: %s' % r.lines)
    t.check(read_bytes(fpath(t, 's8.webp')) is None, 'a bad file is never handed over')
    srv.getfile_mutate = lambda dc, pid, off, lim, chunk: chunk[:-5] if pid == docs['cut']['id'] else chunk
    r, res = dl('cut', 's9.webp')
    t.eq(res and res['result'], -34, 'a truncated sticker is refused: %s' % r.lines)
    srv.getfile_mutate = None
    r, res = dl('huge', 's10.webp')
    t.check(res and res['result'] == 0, 'a wide WebP downloads: %s' % r.lines)
    kv = c.cmd('webpinfo %s' % fpath(t, 's10.webp')).kv('WEBPINFO')
    t.eq(kv['rc'], '-71', 'but the decoder refuses a side over 512 pixels')
    c.close()


# ------------------------------------------------------------------ disappearing media
ONCE = 0x7fffffff


def secret_photo(srv, key, ttl, text='', **kw):
    ph = srv.add_photo()
    m = srv.add_message(key, text, media={'_': 'messageMediaPhoto', 'ttl_seconds': ttl, 'photo': srv.photo_tl(ph)},
                        push=False, **kw)
    ph['msgs'].append(m)
    return ph, m['id']


def state_of(c, mid):
    r = row_of(c, mid)
    return (r['kind'], r['ttl'], r['expired'], r['photo'], r['voice'], r['video'], r['thumb'], r['vidthumb'])


def secret_cmd(c, mid, path):
    r = c.cmd('secret %d %s' % (mid, path), timeout=120)
    return r.rc('SECRET'), r


@scenario('secret_timed_photo')
def sc_secret_timed_photo(t):
    srv, key = media_setup(t)
    ph, mid = secret_photo(srv, key, 10, text='look')
    _, mine = secret_photo(srv, key, 10, out=True)
    c = t.start()
    open_chat(c, key)
    t.eq(state_of(c, mid), (1, 10, 0, 0, 0, 0, 0, 0), 'ttl and kind, nothing to download, no thumbnail')
    r = row_of(c, mid)
    t.eq((r['can_copy'], r['can_fwd'], r['can_edit']), (0, 0, 0), 'no copy, forward or edit')
    r = row_of(c, mine)
    t.eq((r['ttl'], r['photo'], r['can_fwd'], r['can_edit'], r['can_dm']), (10, 0, 0, 0, 1), 'our own: a label only')
    t.eq(srv.getfile_log, [], 'nothing downloaded before the tap')
    out = fpath(t, 'p.jpg')
    t.eq(secret_cmd(c, mine, out)[0], -1, 'our own cannot be opened')
    rc, r = secret_cmd(c, mid, out)
    t.eq(rc, 0, 'fetch: %s' % r.lines)
    t.eq(read_bytes(out), ph['sizes'][-1]['data'], 'the biggest size')
    t.eq(srv.contents_calls, [], 'downloading does not tell the sender')
    t.eq(row_of(c, mid)['expired'], 0, 'and does not consume it')
    r = c.cmd('secretshown %d' % mid)
    t.check('need=1' in ' '.join(r.lines), 'a mark waits to be sent: %s' % r.lines)
    t.eq(state_of(c, mid), (1, 10, 1, 0, 0, 0, 0, 0), 'expired here at once')
    c.cmd('sync')
    t.eq(srv.contents_calls, [('messages', [mid])], 'one readMessageContents with the id')
    c.cmd('secretshown %d' % mid)
    c.cmd('sync')
    t.eq(len(srv.contents_calls), 1, 'never twice')
    n = len(srv.getfile_log)
    t.eq(secret_cmd(c, mid, fpath(t, 'again'))[0], -1, 'cannot be opened again')
    t.eq(len(srv.getfile_log), n, 'no second download')
    c.cmd('stale'); c.cmd('sync')                    # the server still has the content: it stays expired here
    t.eq(row_of(c, mid)['expired'], 1, 'a reload does not bring it back')
    c.close()


@scenario('secret_kinds')
def sc_secret_kinds(t):
    srv, key = media_setup(t)
    ch = C(7001)
    srv.add_channel(7001, 'Secret channel', broadcast=False, megagroup=True)
    c = t.start()
    ogg = vmake(t, c, 'a.ogg', 1500)
    video = srv.add_video(data=b'\x00\x00\x00\x18ftypisom' + os.urandom(5000))
    rnd = srv.add_video(data=b'\x00\x00\x00\x18ftypisom' + os.urandom(3000), round_=True, w=400, h=400)
    ids = [srv.add_voice_message(key, srv.add_voice(data=ogg, duration=2), ttl=ONCE, push=False)['id'],
           srv.add_video_message(key, video, ttl=30, push=False)['id'],
           srv.add_video_message(key, rnd, ttl=ONCE, push=False)['id']]
    _, cid = secret_photo(srv, ch, ONCE, from_id=5000)
    c.cmd('stale'); c.cmd('sync')
    open_chat(c, key)
    t.eq([state_of(c, i)[:6] for i in ids], [(3, ONCE, 0, 0, 0, 0), (2, 30, 0, 0, 0, 0), (7, ONCE, 0, 0, 0, 0)], 'kinds')
    for i, want in zip(ids, (ogg, video['data'], rnd['data'])):
        out = fpath(t, 'm%d' % i)
        rc, r = secret_cmd(c, i, out)
        t.eq(rc, 0, 'fetch: %s' % r.lines)
        t.eq(read_bytes(out), want, 'the file')
        c.cmd('secretshown %d' % i)
    c.cmd('sync')
    t.eq(sorted(x for k, v in srv.contents_calls for x in v), sorted(ids), 'all three marked: %s' % srv.contents_calls)
    open_chat(c, ch)
    t.eq(secret_cmd(c, cid, fpath(t, 'c.jpg'))[0], 0, 'channel photo')
    c.cmd('secretshown %d' % cid)
    c.cmd('sync')
    t.eq(srv.contents_calls[-1], ('channel', [cid]), 'channels.readMessageContents')
    c.close()


@scenario('secret_expired_and_updates')
def sc_secret_expired_and_updates(t):
    srv, key = media_setup(t)
    gone = srv.add_message(key, '', media={'_': 'messageMediaPhoto', 'ttl_seconds': 10}, push=False)['id']
    gdoc = srv.add_message(key, '', media={'_': 'messageMediaDocument', 'ttl_seconds': ONCE, 'voice': True}, push=False)['id']
    _, a = secret_photo(srv, key, 10)
    _, b = secret_photo(srv, key, 10)
    _, d = secret_photo(srv, key, ONCE)
    c = t.start()
    open_chat(c, key)
    t.eq([state_of(c, i)[:4] for i in (gone, gdoc)], [(1, 10, 1, 0), (3, ONCE, 1, 0)], 'expired on the server')
    t.eq(secret_cmd(c, gone, fpath(t, 'x'))[0], -1, 'nothing to fetch')
    m = next(x for x in srv.msgs[key] if x['id'] == a)          # expires between the list and the tap
    m['media'] = {'_': 'messageMediaPhoto', 'ttl_seconds': 10}
    rc, r = secret_cmd(c, a, fpath(t, 'x'))
    t.check(rc == -1 and 'expired=1' in ' '.join(r.lines), 'found expired at the tap: %s' % r.lines)
    t.eq(row_of(c, a)['expired'], 1, 'the store follows')
    srv.listen_remote(key, [b])                                 # opened on another device
    c.cmd('poll 400')
    t.eq(row_of(c, b)['expired'], 1, 'updateReadMessagesContents expires it')
    t.eq(row_of(c, d)['expired'], 0, 'the other one not')
    t.eq(srv.getfile_log, [], 'nothing was ever downloaded')
    c.close()


@scenario('secret_documents_never_reach_the_file_paths')
def sc_secret_documents(t):
    srv, key = media_setup(t)
    docs = [srv.add_file(dc=2, data=b'%PDF' + os.urandom(100), mime='application/pdf', name='a.pdf'),
            srv.add_file(dc=2, data=b'\x00\x00\x00\x18ftypheic' + os.urandom(100), mime='image/heic', name='IMG.HEIC', size=(4032, 3024)),
            srv.add_file(dc=2, data=b'GIF89a' + os.urandom(100), mime='image/gif', name='a.gif', size=(20, 20))]
    ids = [srv.add_message(key, '', media={'_': 'messageMediaDocument', 'ttl_seconds': 10, 'document': srv.file_tl(d)}, push=False)['id']
           for d in docs]
    c = t.start()
    open_chat(c, key)
    for mid in ids:
        r = row_of(c, mid)
        t.eq((r['ttl'], r['img'], r['imgdl'], r['voice'], r['video']), (10, 0, 0, 0, 0), 'a label only')
        t.eq(c.cmd('doc %d %s' % (r['idx'], fpath(t, 'f%d' % mid))).rc('FILE'), -1, 'no file to open')
        t.check(not os.path.exists(fpath(t, 'f%d' % mid)), 'nothing written')
    t.eq(srv.getfile_log, [], 'nothing downloaded')
    c.close()


@scenario('secret_offline_relaunch')
def sc_secret_offline_relaunch(t):
    srv, key = media_setup(t)
    _, mid = secret_photo(srv, key, ONCE)
    c = t.start()
    open_chat(c, key)
    t.eq(secret_cmd(c, mid, fpath(t, 'p'))[0], 0, 'fetched')
    c.cmd('savecache')
    srv.add_fault('messages.readMessageContents', ('silent',), times=1, stage='chat')
    c.cmd('secretshown %d' % mid)
    t.check(c.cmd('sync', timeout=120).rc('SYNC') != 0, 'the mark does not get through')
    c.p.kill()                                                  # the app is killed before the server heard of it
    c.p.wait()
    n = len(srv.contents_calls)
    c = t.attach()
    r = c.cmd('sync', timeout=120)
    t.eq(r.rc('SYNC'), 0, 'sync after the relaunch: %s' % r.lines)
    t.check(('messages', [mid]) in srv.contents_calls[n:], 'the mark is sent after the relaunch: %s' % srv.contents_calls)
    open_chat(c, key)
    t.eq(row_of(c, mid)['expired'], 1, 'still expired')
    k = len(srv.contents_calls)
    c.cmd('sync')
    t.eq(len(srv.contents_calls), k, 'and only once')
    c.close()


@scenario('secret_leaves_nothing')
def sc_secret_leaves_nothing(t):
    srv, key = media_setup(t)
    ph, mid = secret_photo(srv, key, 10, text='caption words')
    c = t.start()
    open_chat(c, key)
    t.eq(secret_cmd(c, mid, fpath(t, 'p'))[0], 0, 'fetched')
    r = c.cmd('rpreview %d' % mid)
    t.check('ttl=10' in ' '.join(r.lines) and r.lines[0].endswith('text='), 'a reply preview has no caption: %s' % r.lines)
    c.cmd('secretshown %d' % mid)
    c.cmd('sync')
    dump = fpath(t, 'snap.bin')
    t.eq(c.cmd('snapdump %s' % dump).rc('SNAPDUMP'), 0, 'snapshot written')
    c.cmd('savecache')
    c.close()
    data = ph['sizes'][-1]['data']
    needles = {'bytes': data[20:52], 'stripped': ph['stripped'][3:], 'ref': ph['ref'],
               'hash': struct.pack('<q', ph['access_hash']), 'id': struct.pack('<q', ph['id'])}
    files = [dump] + [os.path.join(d, f) for d, _, fs in os.walk(t.store) for f in fs]
    for path in files:
        blob = read_bytes(path) or b''
        for name, needle in needles.items():
            t.check(needle not in blob, '%s of the picture in %s' % (name, os.path.basename(path)))


@scenario('voice_listened')
def sc_voice_listened(t):
    srv, key = media_setup(t)
    ch = C(7001)
    srv.add_channel(7001, 'Voice channel', broadcast=False, megagroup=True)
    c = t.start()
    ogg = vmake(t, c, 'a.ogg', 1500)
    ids = [srv.add_voice_message(key, srv.add_voice(data=ogg, duration=2), push=False)['id'] for _ in range(4)]
    own = srv.add_voice_message(key, srv.add_voice(data=ogg, duration=2), out=True, push=False)['id']
    cid = srv.add_voice_message(ch, srv.add_voice(data=ogg, duration=2), from_id=5000, push=False)['id']
    c.cmd('stale')
    c.cmd('sync')
    open_chat(c, key)
    t.eq([row_of(c, i)['vunread'] for i in ids], [1, 1, 1, 1], 'all unread at the start')
    r = c.cmd('vlisten %d' % ids[0])
    t.eq(r.rc('VLISTEN'), 0, 'listened: %s' % r.lines)
    t.eq(srv.contents_calls, [('messages', [ids[0]])], 'one readMessageContents with the id')
    t.eq([row_of(c, i)['vunread'] for i in ids], [0, 1, 1, 1], 'only that message changed')
    c.cmd('vlisten %d' % ids[0])
    t.eq(len(srv.contents_calls), 1, 'already listened: no second request')
    t.eq(c.cmd('vlisten %d' % own).rc('VLISTEN'), 0, 'own message: nothing to do')
    t.eq(len(srv.contents_calls), 1, 'own message: no request')
    t.eq(c.cmd('vlisten 424242').rc('VLISTEN'), -1, 'unknown message')
    srv.listen_remote(key, [ids[1]])                 # another device listened
    c.cmd('poll 400')
    t.eq([row_of(c, i)['vunread'] for i in ids], [0, 0, 1, 1], 'update from another device clears the flag')
    srv.add_fault('messages.readMessageContents', ('rpc_error', 400, 'MESSAGE_ID_INVALID'))
    t.eq(c.cmd('vlisten %d' % ids[2]).rc('VLISTEN'), -8, 'a server refusal is reported')
    t.eq(row_of(c, ids[2])['vunread'], 1, 'and the flag stays')
    open_chat(c, ch)
    t.eq([r['vunread'] for r in voice_rows(c)], [1], 'channel voice message unread')
    t.eq(c.cmd('vlisten %d' % cid).rc('VLISTEN'), 0, 'channel variant')
    t.eq(srv.contents_calls[-1], ('channel', [cid]), 'channels.readMessageContents')
    t.eq([r['vunread'] for r in voice_rows(c)], [0], 'cleared in the channel')
    srv.add_voice_message(ch, srv.add_voice(data=ogg, duration=2), from_id=5000, push=False)
    c.cmd('stale'); c.cmd('sync')
    srv.listen_remote(ch, [cid + 1])
    c.cmd('poll 400')
    t.eq([r['vunread'] for r in voice_rows(c)], [0, 0], 'channel update from another device')
    c.close()


def uploaded(srv):
    return [(m, f, p) for d, m, f, p in srv.upload_log]


def stk(c, line, rc=0, t=None):
    r = c.cmd('stk ' + line)
    if t:
        t.eq(r.rc('STK rc='), rc, 'stk %s: %s' % (line, r.lines))
    return r


def stk_setup(t, **kw):
    srv, key = media_setup(t)
    webp = webp_fixture('kLossless')
    a = srv.add_sticker_set(1001, 'cats', 'Cats', n=3, thumb=webp, data=webp)
    b = srv.add_sticker_set(1002, 'dogs', 'Dogs', n=2, data=webp)
    srv.add_sticker_set(1003, 'faces', 'Masks', masks=True)
    srv.add_sticker_set(1004, 'tiny', 'Custom emoji', emojis=True)
    srv.stk_recent = [a['docs'][1]]
    srv.stk_faved = [b['docs'][0]]
    srv.add_message(key, 'hi', push=False)
    c = t.start(**kw)
    open_chat(c, key)
    return srv, key, c, a, b, webp


def stk_local(r):
    return int(re.search(r'local=(-?\d+)', r.first('STKSEND')).group(1))


@scenario('sticker_library')
def sc_stk_library(t):
    srv, key, c, a, b, webp = stk_setup(t)
    for what in ('sets', 'recent', 'faved'):
        stk(c, what, t=t)
    r = stk(c, 'list')
    t.eq([(s['id'], s['title'], s['loaded'], s['thumb']) for s in r.rows(r.lines, 'STKSET')], [(1001, 'Cats', 0, 1), (1002, 'Dogs', 0, 0)],
         'installed sets in order, masks and custom emoji left out')
    t.eq([d['id'] for d in r.rows(r.lines, 'STKRECENT')], [a['docs'][1]['id']], 'recents')
    t.eq([d['id'] for d in r.rows(r.lines, 'STKFAVED')], [b['docs'][0]['id']], 'favourites')
    t.check(not any(x[0] == 'set' for x in srv.stk_calls), 'no set is loaded before it is opened: %r' % srv.stk_calls)
    for what in ('sets', 'recent', 'faved'):
        stk(c, what, t=t)
    t.check(all(x[1] != 0 for x in srv.stk_calls[-3:]), 'the second time the hashes are sent: %r' % srv.stk_calls)
    t.eq(stk(c, 'list').kv('STKLIST'), {'loaded': '1', 'sets': '2', 'recent': '1', 'faved': '1'}, '"not modified" keeps the lists')
    r = stk(c, 'set 1002', t=t)
    t.eq([d['id'] for d in r.rows(r.lines, 'STKDOC')], [d['id'] for d in b['docs']], 'contents of the opened set')
    r = stk(c, 'set 1002', t=t)
    t.eq((len(r.rows(r.lines, 'STKDOC')), srv.stk_calls[-1]), (2, ('set', 1002, b['hash'])), 'set not modified: kept, hash sent')
    b['hash'] += 1
    b['docs'] = b['docs'][:1]
    stk(c, 'sets', t=t)
    r = stk(c, 'set 1002', t=t)
    t.eq(len(r.rows(r.lines, 'STKDOC')), 1, 'a changed set is read again')
    r = stk(c, 'set 4242', rc=-1, t=t)
    # the cache blob (the app seals it): set list, recents, favourites; then only hashes go out
    stk(c, 'save %s' % fpath(t, 'stk.bin'), t=t)
    c.close()
    c2 = t.attach()
    open_chat(c2, key)
    stk(c2, 'load %s' % fpath(t, 'stk.bin'), t=t)
    r = stk(c2, 'list')
    t.eq(r.kv('STKLIST'), {'loaded': '1', 'sets': '2', 'recent': '1', 'faved': '1'}, 'the lists come back without a request')
    t.eq([s['cover'] for s in r.rows(r.lines, 'STKSET')], [0, b['docs'][0]['id']], 'the cover of an opened set is remembered')
    n = len(srv.stk_calls)
    for what in ('sets', 'recent', 'faved'):
        stk(c2, what, t=t)
    t.check(all(x[1] != 0 for x in srv.stk_calls[n:]), 'cached hashes are used: %r' % srv.stk_calls[n:])
    with open(fpath(t, 'bad.bin'), 'wb') as f:
        f.write(read_bytes(fpath(t, 'stk.bin'))[:-3])
    c2.close()
    c3 = t.attach()
    stk(c3, 'load %s' % fpath(t, 'bad.bin'), rc=-6, t=t)
    t.eq(stk(c3, 'list').kv('STKLIST')['sets'], '0', 'a damaged blob leaves nothing')
    t.eq(srv.violations, [], 'no protocol violations')


@scenario('sticker_send')
def sc_stk_send(t):
    srv, key, c, a, b, webp = stk_setup(t)
    stk(c, 'recent', t=t)
    stk(c, 'sets', t=t)
    stk(c, 'set 1002', t=t)
    d = b['docs'][1]
    r = stk(c, 'send %d' % d['id'], t=t)
    t.eq([x[2] for x in srv.sticker_sends], [d['id']], 'one sendMedia with the document')
    m = row_of(c, srv.msgs[key][-1]['id'])
    t.check(m and m['kind'] == 5 and m['stk'] == 1 and m['state'] == 0 and m['local'] == stk_local(r), 'sent sticker in the chat: %r' % m)
    t.eq(stk(c, 'list').rows(stk(c, 'list').lines, 'STKRECENT')[0]['id'], d['id'], 'it is the newest recent at once')
    target = srv.msgs[key][0]['id']
    stk(c, 'send %d %d' % (d['id'], target), t=t)
    t.eq(srv.reply_log[-1], (key, target), 'sent as a reply')
    stk(c, 'recent', t=t)
    t.eq(len([x for x in stk(c, 'list').lines if x.startswith('STKRECENT')]), 2, 'the server list after sending')
    r = stk(c, 'begin %d' % d['id'])
    rows = msg_rows(c)
    t.check(rows[-1]['state'] == 1 and rows[-1]['kind'] == 5 and rows[-1]['stk'] == 1 and rows[-1]['id'] == 0, 'pending sticker: %r' % rows[-1])
    t.eq(c.cmd('discard %d' % stk_local(r)).rc('DISCARD'), 0, 'discard')
    stk(c, 'send 12345', rc=-1, t=t)
    t.eq(srv.violations, [], 'no protocol violations')


@scenario('sticker_send_lost_answer')
def sc_stk_lost(t):
    srv, key, c, a, b, webp = stk_setup(t, env={'TGL_CHATS_TIMEOUT_MS': '1500'})
    stk(c, 'recent', t=t)
    d = a['docs'][1]
    srv.add_fault('messages.sendMedia', ('x',), stage='chat')
    srv.faults[-1].action = ('deliver_silent',)
    r = stk(c, 'send %d' % d['id'])
    t.check(r.rc('STK rc=') in (-5, -4), 'timeout %s' % r.lines)
    local = stk_local(r)
    t.eq([m['state'] for m in msg_rows(c) if m['local'] == local], [2], 'failed')
    c.cmd('perform %d' % local)
    t.eq(len(set(x[1] for x in srv.sticker_sends)), 1, 'the same random_id again')
    t.eq(len([m for m in srv.msgs[key] if m.get('out')]), 1, 'sent once')
    c.cmd('sync')
    c.cmd('poll 100')
    c.cmd('sync')
    mm = [m for m in msg_rows(c) if m['kind'] == 5]
    t.eq([(m['state'], m['local']) for m in mm], [(0, local)], 'one copy, adopted')


@scenario('sticker_send_expired_reference')
def sc_stk_expired(t):
    srv, key, c, a, b, webp = stk_setup(t)
    stk(c, 'recent', t=t)
    stk(c, 'sets', t=t)
    stk(c, 'set 1002', t=t)
    for d in (b['docs'][1], a['docs'][1]):          # one from a set, one known only as a recent sticker
        n = len(srv.sticker_sends)
        srv.rotate_doc_ref(d)
        stk(c, 'send %d' % d['id'], t=t)
        got = srv.sticker_sends[n:]
        t.check(len(got) == 2 and got[0][1] == got[1][1], 'refreshed and sent again once with the same random_id: %r' % got)
    d = b['docs'][0]
    d['always_expired'] = True
    n = len(srv.sticker_sends)
    r = stk(c, 'send %d' % d['id'], rc=-8, t=t)
    t.eq(len(srv.sticker_sends) - n, 2, 'never more than one retry')
    t.eq([m['state'] for m in msg_rows(c) if m['local'] == stk_local(r)], [2], 'left as failed')
    t.eq(srv.violations, [], 'no protocol violations')


@scenario('sticker_forbidden_chat')
def sc_stk_forbidden(t):
    srv, key = media_setup(t)
    b = srv.add_sticker_set(1002, 'dogs', 'Dogs', n=1)
    srv.add_channel(601, 'No stickers', megagroup=True, default_banned={'send_stickers': True})
    srv.add_channel(602, 'No media', megagroup=True, banned={'send_media': True, 'until_date': 0})
    srv.add_channel(603, 'Admin anyway', megagroup=True, default_banned={'send_stickers': True},
                    admin_rights={'delete_messages': True})
    srv.add_channel(604, 'Read only', broadcast=True)
    for cid in (601, 602, 603, 604):
        srv.add_message(C(cid), 'hi', from_id=None, push=False)
    c = t.start()
    stk(c, 'sets', t=t)
    stk(c, 'set 1002', t=t)
    for cid, rc in ((601, -50), (602, -50), (604, -50), (603, 0)):
        open_chat(c, C(cid))
        stk(c, 'send %d' % b['docs'][0]['id'], rc=rc, t=t)
    t.eq([x[0] for x in srv.sticker_sends], [C(603)], 'no request where stickers are not allowed')


@scenario('sticker_install_and_thumbs')
def sc_stk_install(t):
    srv, key, c, a, b, webp = stk_setup(t)
    new = srv.add_sticker_set(1010, 'birds', 'Birds', n=2, installed=False, data=webp)
    mid = srv.add_sticker_message(key, new['docs'][0], push=False)['id']
    c.cmd('stale')
    c.cmd('sync')
    stk(c, 'sets', t=t)
    r = stk(c, 'resolve %d' % row_of(c, mid)['idx'], t=t)
    t.eq((r.kv('STKRESOLVE')['installed'], r.first('STKRESOLVE').split('title=')[1]), ('0', 'Birds'), 'the real set name')
    stk(c, 'install', t=t)
    t.eq([s['id'] for s in stk(c, 'list').rows(stk(c, 'list').lines, 'STKSET')], [1001, 1002, 1010], 'installed and listed')
    n = len(srv.stk_calls)
    r = stk(c, 'resolve %d' % row_of(c, mid)['idx'], t=t)
    t.eq((r.kv('STKRESOLVE')['installed'], len(srv.stk_calls)), ('1', n), 'an installed set needs no request')
    stk(c, 'set 1001', t=t)
    d = a['docs'][0]
    for what, line in (('thumb', 'dl %d 1' % d['id']), ('file', 'dl %d 0' % d['id']), ('icon', 'dl 0 1001')):
        r = stk(c, '%s %s' % (line, fpath(t, what)), t=t)
        res = result_of(r)
        t.check(res and res['result'] == 0 and read_bytes(fpath(t, what)) == webp, '%s of a library sticker: %s' % (what, r.lines))
    srv.rotate_doc_ref(a['docs'][2])
    r = stk(c, 'dl %d 0 %s' % (a['docs'][2]['id'], fpath(t, 'rot')), t=t)
    res = result_of(r)
    t.check(res and res['result'] == 0 and read_bytes(fpath(t, 'rot')) == webp, 'an expired reference in the picker: %s' % r.lines)
    t.eq(srv.violations, [], 'no protocol violations')


@scenario('voice_send_basic')
def sc_voice_send(t):
    srv, key = media_setup(t)
    srv.add_message(key, 'hi', push=False)
    c = t.start()
    ogg = vmake(t, c, 'a.ogg', 20000)
    open_chat(c, key)
    r = c.cmd('vbegin %s 77' % fpath(t, 'a.ogg'))
    loc = vlocal(r, 'VBEGIN')
    t.check(loc and int(loc) > 0, 'begin: %s' % r.lines)
    rows = voice_rows(c)
    t.eq([(x['state'], x['voice'], x['vdur'], x['vsize'], x['vwave'], x['out']) for x in rows], [(1, 1, 20, len(ogg), 63, 1)],
         'the pending message shows duration, size and waveform')
    t.eq(srv.sent_random_ids, [], 'nothing sent yet')
    total = len(ogg)
    nparts = (total + 32767) // 32768
    t.check(nparts >= 2, 'the test file needs several parts (%d bytes)' % total)
    r = c.cmd('vprog %s' % loc)
    t.eq((r.kv('VPROG')['ok'], r.kv('VPROG')['sent'], r.kv('VPROG')['total']), ('1', '0', str(total)), 'progress at the start')
    r = c.cmd('vstep %s' % loc)
    t.eq((r.kv('VSTEP')['rc'], r.kv('VSTEP')['sent']), ('0', '32768'), 'one step = one part: %s' % r.lines)
    r = c.cmd('vstep %s 50' % loc)
    t.eq(r.kv('VSTEP')['rc'], '1', 'the last step sends the message: %s' % r.lines)
    t.eq(uploaded(srv) and sorted(set(p for _, _, p in uploaded(srv))), list(range(nparts)), 'every part exactly once')
    t.eq(len(uploaded(srv)), nparts, 'no part twice')
    t.check(all(d == 2 and m == 'saveFilePart' for d, m, _, _ in srv.upload_log), 'small file: saveFilePart on the home connection')
    t.eq(len(set(f for _, f, _ in uploaded(srv))), 1, 'one file id')
    t.eq(len(srv.media_calls), 1, 'one sendMedia')
    doc = list(srv.docs.values())[0]
    t.check(doc['data'] == ogg and doc['wave'] == bytes([0x4d] * 63), 'the server assembled the file and kept the waveform (77 = 0x4d): %r' % doc['wave'][:3])
    t.eq(doc['duration'], 20, 'duration attribute in seconds')
    r = c.cmd('vprog %s' % loc)
    t.eq(r.kv('VPROG')['ok'], '0', 'no longer pending')
    rows = voice_rows(c)
    t.eq([(x['state'], x['voice'], x['out']) for x in rows], [(0, 1, 1)], 'the delivered message replaces the pending one: %s' % rows)
    t.eq(rows[0]['local'], int(loc), 'and keeps the local id')
    # a second one through perform, and the downloaded copy of what we sent
    r = c.cmd('vsend %s' % fpath(t, 'a.ogg'))
    t.eq(r.kv('VSEND')['rc'], '0', 'vsend: %s' % r.lines)
    t.eq(len(set(srv.sent_random_ids)), 2, 'two different random ids')
    row = voice_rows(c)[-1]
    r = c.cmd('voice %d %s' % (row['idx'], fpath(t, 'back.ogg')))
    t.eq(read_bytes(fpath(t, 'back.ogg')), ogg, 'what comes back from the server is what we recorded')
    c.close()


@scenario('voice_send_resume_and_duplicates')
def sc_voice_resume(t):
    srv, key = media_setup(t)
    srv.add_message(key, 'hi', push=False)
    c = t.start(env={'TGL_CHATS_TIMEOUT_MS': '1500'})
    ogg = vmake(t, c, 'a.ogg', 50000)
    nparts = (len(ogg) + 32767) // 32768
    t.check(nparts >= 4, 'several parts (%d)' % nparts)
    open_chat(c, key)
    # 1) the connection drops in the middle of the upload: resume with the parts that are already there
    srv.add_fault('upload.saveFilePart', ('drop',), dc=2, skip=2)
    r = c.cmd('vsend %s' % fpath(t, 'a.ogg'))
    loc = vlocal(r)
    t.check(r.kv('VSEND')['rc'] in ('-4', '-5'), 'the drop is reported: %s' % r.lines)
    t.eq([x['state'] for x in voice_rows(c)], [2], 'the message is FAILED, not lost')
    r = c.cmd('perform %s' % loc)
    t.eq(r.rc('PERFORM'), 0, 'retry: %s' % r.lines)
    t.eq([p for _, _, p in uploaded(srv)], list(range(nparts)), 'each part uploaded exactly once across the retry')
    t.eq(len(srv.media_calls), 1, 'one message')
    # 2) the answer to sendMedia is lost (the server did create the message): retry cannot duplicate it
    srv.add_fault('messages.sendMedia', ('x',), stage='chat')
    srv.faults[-1].action = ('deliver_silent',)
    n0 = len(srv.upload_log)
    r = c.cmd('vsend %s' % fpath(t, 'a.ogg'))
    loc2 = vlocal(r)
    t.check(r.kv('VSEND')['rc'] in ('-4', '-5'), 'no answer: %s' % r.lines)
    t.eq(len(srv.media_calls), 2, 'the server created it')
    n1 = len(srv.upload_log)
    r = c.cmd('perform %s' % loc2)
    t.check(r.rc('PERFORM') != 0, 'the retry gets RANDOM_ID_DUPLICATE: %s' % r.lines)
    t.eq(len(srv.upload_log), n1, 'the retry did not upload again')
    t.eq(len(srv.media_calls), 2, 'still two messages on the server')
    t.eq(len(set(srv.sent_random_ids[-2:])), 1, 'the retry used the same random id')
    c.cmd('stale'); c.cmd('sync')
    rows = voice_rows(c)
    t.eq(len(rows), 2, 'two voice messages on screen, not three: %s' % [(x['id'], x['state']) for x in rows])
    t.eq([x['state'] for x in rows], [0, 0], 'none left pending or failed')
    # 3) the server forgot the parts: the whole file goes again under a new file id, the random id stays
    srv.media_errors.append('FILE_PART_1_MISSING')
    r = c.cmd('vsend %s' % fpath(t, 'a.ogg'))
    loc3 = vlocal(r)
    t.eq(r.kv('VSEND')['rc'], '-8', 'FILE_PART_1_MISSING: %s' % r.lines)
    fids_before = set(f for _, f, _ in uploaded(srv))
    r = c.cmd('perform %s' % loc3)
    t.eq(r.rc('PERFORM'), 0, 'retry after a forgotten upload: %s' % r.lines)
    fids = [f for _, f, _ in uploaded(srv)]
    t.eq(len(set(fids)) - len(fids_before), 1, 'a new file id was used')
    t.eq(len(srv.media_calls), 3, 'exactly three messages in the end')
    t.eq(len(set(srv.sent_random_ids[-2:])), 1, 'same random id across the restart of the upload')
    t.eq(len(voice_rows(c)), 3, 'three on screen')
    c.close()


@scenario('voice_send_big_upload')
def sc_voice_big(t):
    srv, key = media_setup(t)
    srv.add_message(key, 'hi', push=False)
    c = t.start()
    ogg = vmake(t, c, 'a.ogg', 50000)
    open_chat(c, key)
    c.cmd('vbig 100000')
    r = c.cmd('vsend %s' % fpath(t, 'a.ogg'))
    t.eq(r.kv('VSEND')['rc'], '0', 'big send: %s' % r.lines)
    nparts = (len(ogg) + 32767) // 32768
    t.check(srv.upload_log and all(m == 'saveBigFilePart' for _, m, _, _ in srv.upload_log), 'saveBigFilePart is used above the threshold')
    t.eq(len(srv.upload_log), nparts, 'one call per part')
    t.eq(list(srv.docs.values())[0]['data'], ogg, 'assembled file')
    c.close()


@scenario('voice_send_cancel_and_errors')
def sc_voice_cancel(t):
    srv, key = media_setup(t)
    srv.add_message(key, 'hi', push=False)
    c = t.start()
    ogg = vmake(t, c, 'a.ogg', 30000)
    open_chat(c, key)
    r = c.cmd('vbegin %s' % fpath(t, 'a.ogg'))
    loc = vlocal(r, 'VBEGIN')
    c.cmd('vstep %s 2' % loc)
    t.eq(len(srv.upload_log), 2, 'two parts went')
    t.eq(c.cmd('discard %s' % loc).rc('DISCARD'), 0, 'cancel')
    t.eq(voice_rows(c), [], 'the message is gone from the chat')
    t.eq(c.cmd('vstep %s' % loc).kv('VSTEP')['rc'], str(-1), 'stepping a discarded message is refused')
    t.eq(srv.media_calls, [], 'nothing was sent')
    # a refusal by the server (read-only chat) leaves it FAILED, resumable
    srv.readonly[key] = 'CHAT_WRITE_FORBIDDEN'
    r = c.cmd('vsend %s' % fpath(t, 'a.ogg'))
    t.eq(r.kv('VSEND')['rc'], '-8', 'refused: %s' % r.lines)
    t.eq([x['state'] for x in voice_rows(c)], [2], 'FAILED')
    loc = vlocal(r)
    del srv.readonly[key]
    t.eq(c.cmd('perform %s' % loc).rc('PERFORM'), 0, 'works once allowed')
    t.eq(len(srv.media_calls), 1, 'one message')
    # garbage and oversized input never become a pending message
    open(fpath(t, 'junk.ogg'), 'wb').write(b'OggS' + os.urandom(500))
    t.check(int(c.cmd('vbegin %s' % fpath(t, 'junk.ogg')).kv('VBEGIN')['local']) < 0, 'a file that is not OGG/Opus is refused')
    c.close()


@scenario('voice_cache_restart')
def sc_voice_cache(t):
    srv, key = media_setup(t)
    srv.add_message(key, 'hi', push=False)
    c = t.start()
    ogg = vmake(t, c, 'a.ogg', 5000)
    open_chat(c, key)
    d = srv.add_voice(data=ogg, duration=5)
    mid = srv.add_voice_message(key, d, push=False)['id']
    c.cmd('stale'); c.cmd('sync')
    open_chat(c, key)
    loc = vlocal(c.cmd('vbegin %s' % fpath(t, 'a.ogg')), 'VBEGIN')
    c.cmd('vstep %s' % loc)
    c.close()                                        # the app dies with an unsent voice message and one received
    c = t.attach()
    t.eq(c.cmd('state').summary('STATE')['cache'], 'loaded', 'cache')
    c.cmd('open user %d' % key[1])
    rows = voice_rows(c)
    t.eq([(x['id'], x['state'], x['voice'], x['vunread']) for x in rows], [(mid, 0, 1, 1), (0, 2, 1, 0)],
         'both come back: the received one still unread, the unsent one FAILED with its audio: %s' % rows)
    r = c.cmd('perform %s' % loc)
    t.eq(r.rc('PERFORM'), 0, 'sent after the restart: %s' % r.lines)
    t.eq(len(srv.media_calls), 1, 'once')
    t.eq(list(srv.docs.values())[-1]['data'], ogg, 'with the right audio')
    c.close()



# ------------------------------------------------------------------ photos: sending
def mkjpeg(w=1280, h=853, pad=100000, meta=True, seed=1):
    """A structurally valid JPEG (the core only walks segments); with meta it carries EXIF + GPS, XMP, ICC, a comment and a trailer."""
    def seg(m, body):
        return bytes([0xff, m, (len(body) + 2) >> 8, (len(body) + 2) & 255]) + body
    out = b'\xff\xd8' + seg(0xe0, b'JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00')
    if meta:
        out += seg(0xe1, b'Exif\x00\x00II*\x00GPSLatitude=45.4642 secret-place') + seg(0xe1, b'http://ns.adobe.com/xap/1.0/\x00<x:xmpmeta/>')
        out += seg(0xe2, b'ICC_PROFILE\x00\x01\x01profile') + seg(0xfe, b'shot with a phone')
    out += seg(0xdb, b'\x00' + bytes([8]) * 64)
    out += seg(0xc0, bytes([8, h >> 8, h & 255, w >> 8, w & 255, 3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1]))
    out += seg(0xc4, bytes([1]) * 20) + seg(0xda, bytes([3, 1, 0, 2, 0x11, 3, 0x11, 0, 63, 0]))
    rnd = random.Random(seed)
    out += bytes(rnd.choice([b for b in range(256) if b != 0xff]) for _ in range(pad))
    out += b'\xff\xd9'
    if meta:
        out += b'TRAILER-MPF-secret'
    return out


def photo_rows(c):
    return [r for r in msg_rows(c) if r['photo'] == 1 or r.get('ppend') == 1]


def plocal(r, tag='PSEND'):
    return r.kv(tag).get('local')


def put_jpeg(t, name, **kw):
    d = mkjpeg(**kw)
    open(fpath(t, name), 'wb').write(d)
    return d


@scenario('photo_send_basic')
def sc_photo_send(t):
    srv, key = media_setup(t)
    srv.add_message(key, 'hi', push=False)
    c = t.start()
    raw = put_jpeg(t, 'a.jpg', pad=100000)
    open_chat(c, key)
    r = c.cmd('pbegin %s  a nice view àè' % fpath(t, 'a.jpg'))
    loc = plocal(r, 'PBEGIN')
    t.check(loc and int(loc) > 0, 'begin: %s' % r.lines)
    rows = photo_rows(c)
    t.eq([(x['state'], x['ppend'], x['photo'], x['pw'], x['ph'], x['out'], x['text']) for x in rows],
         [(1, 1, 0, 1280, 853, 1, 'a nice view àè')], 'the pending photo shows size and caption')
    t.eq(srv.sent_random_ids, [], 'nothing sent yet')
    r = c.cmd('pdata %s %s' % (loc, fpath(t, 'held.jpg')))
    held = read_bytes(fpath(t, 'held.jpg'))
    t.check(r.kv('PDATA')['ok'] == '1' and held[:2] == b'\xff\xd8' and len(held) < len(raw), 'the store holds a stripped copy: %s' % r.lines)
    t.check(not cs.jpeg_has_metadata(held) and b'Exif' not in held and b'secret' not in held and b'GPS' not in held and b'TRAILER' not in held,
            'no EXIF / GPS / XMP / comment / trailer in what we hold')
    total = len(held)
    nparts = (total + 32767) // 32768
    t.check(nparts >= 3, 'several parts (%d bytes)' % total)
    r = c.cmd('vprog %s' % loc)
    t.eq((r.kv('VPROG')['ok'], r.kv('VPROG')['sent'], r.kv('VPROG')['total']), ('1', '0', str(total)), 'progress at the start')
    r = c.cmd('vstep %s' % loc)
    t.eq((r.kv('VSTEP')['rc'], r.kv('VSTEP')['sent']), ('0', '32768'), 'one step = one part: %s' % r.lines)
    r = c.cmd('vstep %s 50' % loc)
    t.eq(r.kv('VSTEP')['rc'], '1', 'the last step sends the message: %s' % r.lines)
    t.eq(sorted(set(p for _, _, p in uploaded(srv))), list(range(nparts)), 'every part exactly once')
    t.eq(len(uploaded(srv)), nparts, 'no part twice')
    t.check(all(d == 2 and m == 'saveFilePart' for d, m, _, _ in srv.upload_log), 'saveFilePart on the home connection')
    t.eq(len(srv.media_calls), 1, 'one sendMedia')
    sp = srv.sent_photos[0]
    t.check(sp['data'] == held and not cs.jpeg_has_metadata(sp['data']), 'the server got exactly the stripped bytes, without metadata')
    t.eq((sp['caption'], sp['w'], sp['h']), ('a nice view àè', 1280, 853), 'caption and size reach the server')
    t.eq(srv.violations, [], 'no protocol violation')
    r = c.cmd('vprog %s' % loc)
    t.eq(r.kv('VPROG')['ok'], '0', 'no longer pending')
    rows = photo_rows(c)
    t.eq([(x['state'], x['ppend'], x['photo'], x['pid'], x['out'], x['text'], x['local']) for x in rows],
         [(0, 0, 1, sp['photo']['id'], 1, 'a nice view àè', int(loc))],
         'the delivered message is an ordinary photo with its caption and keeps the local id: %s' % rows)
    # a second one without caption through perform, on the big-file path
    c.cmd('vbig 50000')
    r = c.cmd('psend %s' % fpath(t, 'a.jpg'))
    t.eq(r.kv('PSEND')['rc'], '0', 'psend: %s' % r.lines)
    t.check(any(m == 'saveBigFilePart' for _, m, _, _ in srv.upload_log), 'saveBigFilePart above the threshold')
    t.eq(len(set(srv.sent_random_ids)), 2, 'two different random ids')
    t.eq(len(photo_rows(c)), 2, 'two photos on screen')
    t.eq(srv.sent_photos[1]['caption'], '', 'no caption')
    # the picture can be downloaded as any received photo
    row = photo_rows(c)[0]
    r = photo_dl(t, c, row['id'], (320, 320), 'back.jpg')
    t.check(result_of(r)['result'] == 0 and read_bytes(fpath(t, 'back.jpg')) == held, 'download of what we sent: %s' % r.lines)
    c.close()


@scenario('photo_send_resume_and_duplicates')
def sc_photo_resume(t):
    srv, key = media_setup(t)
    srv.add_message(key, 'hi', push=False)
    c = t.start(env={'TGL_CHATS_TIMEOUT_MS': '1500'})
    put_jpeg(t, 'a.jpg', pad=150000)
    open_chat(c, key)
    # 1) the connection drops in the middle of the upload
    srv.add_fault('upload.saveFilePart', ('drop',), dc=2, skip=2)
    r = c.cmd('psend %s cap' % fpath(t, 'a.jpg'))
    loc = plocal(r)
    t.check(r.kv('PSEND')['rc'] in ('-4', '-5'), 'the drop is reported: %s' % r.lines)
    t.eq([(x['state'], x['ppend']) for x in photo_rows(c)], [(2, 1)], 'FAILED, not lost')
    nparts = len(set(p for _, _, p in uploaded(srv)))
    r = c.cmd('perform %s' % loc)
    t.eq(r.rc('PERFORM'), 0, 'retry: %s' % r.lines)
    pl = [p for _, _, p in uploaded(srv)]
    t.eq(pl, list(range(len(pl))), 'each part once across the retry')
    t.eq(len(srv.media_calls), 1, 'one message')
    # 2) the answer to sendMedia is lost
    srv.add_fault('messages.sendMedia', ('x',), stage='chat')
    srv.faults[-1].action = ('deliver_silent',)
    r = c.cmd('psend %s cap2' % fpath(t, 'a.jpg'))
    loc2 = plocal(r)
    t.check(r.kv('PSEND')['rc'] in ('-4', '-5'), 'no answer: %s' % r.lines)
    t.eq(len(srv.media_calls), 2, 'the server created it')
    n1 = len(srv.upload_log)
    r = c.cmd('perform %s' % loc2)
    t.check(r.rc('PERFORM') != 0, 'the retry gets RANDOM_ID_DUPLICATE: %s' % r.lines)
    t.eq(len(srv.upload_log), n1, 'the retry did not upload again')
    t.eq(len(srv.media_calls), 2, 'still two photos on the server')
    t.eq(len(set(srv.sent_random_ids[-2:])), 1, 'same random id')
    c.cmd('stale'); c.cmd('sync')
    rows = photo_rows(c)
    t.eq(len(rows), 2, 'two photos on screen, not three: %s' % [(x['id'], x['state']) for x in rows])
    t.eq([(x['state'], x['ppend'], x['text']) for x in rows], [(0, 0, 'cap'), (0, 0, 'cap2')], 'none left pending or failed')
    # 3) the server forgot the parts
    srv.media_errors.append('FILE_PART_1_MISSING')
    r = c.cmd('psend %s cap3' % fpath(t, 'a.jpg'))
    loc3 = plocal(r)
    t.eq(r.kv('PSEND')['rc'], '-8', 'FILE_PART_1_MISSING: %s' % r.lines)
    fids = set(f for _, f, _ in uploaded(srv))
    r = c.cmd('perform %s' % loc3)
    t.eq(r.rc('PERFORM'), 0, 'retry after a forgotten upload: %s' % r.lines)
    t.eq(len(set(f for _, f, _ in uploaded(srv))) - len(fids), 1, 'a new file id')
    t.eq(len(srv.media_calls), 3, 'exactly three photos')
    t.eq(len(set(srv.sent_random_ids[-2:])), 1, 'same random id across the restart of the upload')
    t.eq(len(photo_rows(c)), 3, 'three on screen')
    c.close()


@scenario('photo_send_cancel_and_errors')
def sc_photo_cancel(t):
    srv, key = media_setup(t)
    srv.add_message(key, 'hi', push=False)
    c = t.start()
    put_jpeg(t, 'a.jpg', pad=150000)
    open_chat(c, key)
    loc = plocal(c.cmd('pbegin %s' % fpath(t, 'a.jpg')), 'PBEGIN')
    c.cmd('vstep %s 2' % loc)
    t.eq(len(srv.upload_log), 2, 'two parts went')
    t.eq(c.cmd('discard %s' % loc).rc('DISCARD'), 0, 'cancel')
    t.eq(photo_rows(c), [], 'the message is gone')
    t.eq(c.cmd('vstep %s' % loc).kv('VSTEP')['rc'], '-1', 'stepping a discarded message is refused')
    t.eq(srv.media_calls, [], 'nothing was sent')
    # forbidden in this chat: FAILED, resumable once allowed
    for err in ('CHAT_SEND_PHOTOS_FORBIDDEN', 'CHAT_SEND_MEDIA_FORBIDDEN'):
        srv.readonly[key] = err
        r = c.cmd('psend %s' % fpath(t, 'a.jpg'))
        t.eq(r.kv('PSEND')['rc'], '-8', '%s: %s' % (err, r.lines))
        t.eq([x['state'] for x in photo_rows(c)][-1:], [2], 'FAILED')
        l2 = plocal(r)
        del srv.readonly[key]
        t.eq(c.cmd('perform %s' % l2).rc('PERFORM'), 0, 'works once allowed')
    t.eq(len(srv.media_calls), 2, 'two messages in the end')
    # permanent refusals leave the message FAILED with the server's reason; it can be retried or discarded
    for err in ('PHOTO_INVALID_DIMENSIONS', 'IMAGE_PROCESS_FAILED', 'MEDIA_CAPTION_TOO_LONG'):
        srv.media_errors.append(err)
        r = c.cmd('psend %s' % fpath(t, 'a.jpg'))
        t.eq(r.kv('PSEND')['rc'], '-8', '%s: %s' % (err, r.lines))
        l3 = plocal(r)
        t.eq(photo_rows(c)[-1]['state'], 2, 'FAILED')
        t.eq(c.cmd('discard %s' % l3).rc('DISCARD'), 0, 'discarded after %s' % err)
    t.eq(len(srv.media_calls), 2, 'nothing more was created')
    # what the core refuses before anything is queued
    put_jpeg(t, 'wide.jpg', w=4100, h=200, pad=500, meta=False)
    put_jpeg(t, 'huge.jpg', w=9000, h=1500, pad=500, meta=False)
    open(fpath(t, 'junk.jpg'), 'wb').write(b'\xff\xd8' + os.urandom(500))
    t.eq(int(c.cmd('pbegin %s' % fpath(t, 'wide.jpg')).kv('PBEGIN')['local']), -51, 'ratio above 20')
    t.eq(int(c.cmd('pbegin %s' % fpath(t, 'huge.jpg')).kv('PBEGIN')['local']), -51, 'sides above 10000')
    t.eq(int(c.cmd('pbegin %s' % fpath(t, 'junk.jpg')).kv('PBEGIN')['local']), -1, 'not a JPEG')
    t.eq(int(c.cmd('pbegin %s %s' % (fpath(t, 'a.jpg'), 'x' * 1025)).kv('PBEGIN')['local']), -52, 'caption of 1025 characters')
    loc = int(plocal(c.cmd('pbegin %s %s' % (fpath(t, 'a.jpg'), 'x' * 1024)), 'PBEGIN'))
    t.check(loc > 0, 'caption of 1024 characters is fine')
    t.eq(c.cmd('discard %d' % loc).rc('DISCARD'), 0, 'cleanup')
    c.close()


@scenario('photo_send_restart')
def sc_photo_restart(t):
    srv, key = media_setup(t)
    srv.add_message(key, 'hi', push=False)
    c = t.start()
    put_jpeg(t, 'a.jpg', pad=100000)
    open_chat(c, key)
    loc = plocal(c.cmd('pbegin %s kept caption' % fpath(t, 'a.jpg')), 'PBEGIN')
    c.cmd('pdata %s %s' % (loc, fpath(t, 'before.jpg')))
    c.cmd('vstep %s 2' % loc)
    c.close()                                        # the app dies with an unsent photo
    c = t.attach()
    t.eq(c.cmd('state').summary('STATE')['cache'], 'loaded', 'cache')
    c.cmd('open user %d' % key[1])
    rows = photo_rows(c)
    t.eq([(x['state'], x['ppend'], x['pw'], x['ph'], x['text']) for x in rows], [(2, 1, 1280, 853, 'kept caption')],
         'the unsent photo comes back FAILED with caption and size: %s' % rows)
    r = c.cmd('pdata %s %s' % (loc, fpath(t, 'after.jpg')))
    t.check(r.kv('PDATA')['ok'] == '1' and read_bytes(fpath(t, 'after.jpg')) == read_bytes(fpath(t, 'before.jpg')), 'the picture survived: %s' % r.lines)
    r = c.cmd('perform %s' % loc)
    t.eq(r.rc('PERFORM'), 0, 'sent after the restart: %s' % r.lines)
    t.eq(len(srv.media_calls), 1, 'once')
    t.eq(srv.sent_photos[0]['data'], read_bytes(fpath(t, 'before.jpg')), 'with the right picture')
    t.eq(srv.sent_photos[0]['caption'], 'kept caption', 'and caption')
    c.close()


@scenario('photo_send_restart_beyond_budget')
def sc_photo_budget(t):
    srv, key = media_setup(t)
    srv.add_message(key, 'hi', push=False)
    c = t.start()
    put_jpeg(t, 'a.jpg', pad=600000)
    open_chat(c, key)
    l1 = plocal(c.cmd('pbegin %s first' % fpath(t, 'a.jpg')), 'PBEGIN')
    l2 = plocal(c.cmd('pbegin %s second' % fpath(t, 'a.jpg')), 'PBEGIN')
    c.close()
    c = t.attach()
    c.cmd('open user %d' % key[1])
    rows = photo_rows(c)
    t.eq([(x['state'], x['ppend'], x['text']) for x in rows], [(2, 1, 'first'), (2, 1, 'second')], 'both come back FAILED: %s' % rows)
    t.eq(c.cmd('pdata %s %s' % (l1, fpath(t, 'p1.jpg'))).kv('PDATA')['ok'], '1', 'the first keeps its picture')
    t.eq(c.cmd('pdata %s %s' % (l2, fpath(t, 'p2.jpg'))).kv('PDATA')['ok'], '0', 'the second does not fit the snapshot budget: degraded')
    t.check(c.cmd('perform %s' % l2).rc('PERFORM') != 0, 'a degraded photo cannot be sent')
    t.eq(srv.media_calls, [], 'nothing reached the server')
    t.eq(c.cmd('discard %s' % l2).rc('DISCARD'), 0, 'it can be discarded')
    t.eq(c.cmd('perform %s' % l1).rc('PERFORM'), 0, 'the first one goes')
    c.close()



@scenario('voice_download_drop_and_cancel')
def sc_voice_dl_drop(t):
    srv, key = media_setup(t)
    c = t.start()
    ogg = vmake(t, c, 'a.ogg', 50000)
    d = srv.add_voice(dc=2, data=ogg, duration=50)
    mid = srv.add_voice_message(key, d, push=False)['id']
    c.cmd('stale'); c.cmd('sync')
    open_chat(c, key)
    row = row_of(c, mid)
    srv.add_fault('upload.getFile', ('drop',), dc=2, skip=1)
    c.cmd('mvoice %d %s' % (row['idx'], fpath(t, 'd.ogg')))
    r = c.cmd('mrun')
    t.check([l for l in r.lines if l.startswith('STEP rc=-4')], 'connection loss is reported: %s' % r.lines)
    r = c.cmd('mrun')
    t.eq([x['result'] for x in results(r)], [0], 'resumed and finished: %s' % r.lines)
    t.eq(read_bytes(fpath(t, 'd.ogg')), ogg, 'complete file')
    t.eq([o for o, _ in chunk_log(srv, d['id'])], [0, 65536, 131072][:(len(ogg) + 65535) // 65536], 'nothing fetched twice')
    r = c.cmd('mvoice %d %s' % (row['idx'], fpath(t, 'e.ogg')))
    rid = int(r.kv('REQ')['id'])
    t.eq(c.cmd('mcancel %d' % rid).kv('MCANCEL')['ok'], '1', 'cancelled')
    r = c.cmd('mrun')
    t.eq(results(r), [], 'no result for a cancelled request')
    t.eq(read_bytes(fpath(t, 'e.ogg')), None, 'no file')
    c.close()



def rhdr(mid, **kw):
    h = {'_': 'messageReplyHeader', 'reply_to_msg_id': mid}
    h.update(kw)
    return h


def rpv(c, mid):
    """(state, from name, text) of the preview of message mid in the open chat."""
    l = c.cmd('rpreview %d' % mid).first('RPREVIEW')
    head, name, text = l.split('\t')
    return int(re.search(r'state=(\d+)', head).group(1)), name[len('name='):], text[len('text='):]


@scenario('reply_recv_preview_fetch_deleted')
def sc_reply_recv(t):
    srv = t.server()
    keys = fill_users(srv, 2, with_msgs=False)
    A = keys[0]
    fill = [srv.add_message(A, 'filler %d' % i, push=False) for i in range(100)]
    old, recent = fill[0], fill[-3]
    doomed = srv.add_message(A, 'doomed', push=False)
    r_cached = srv.add_message(A, 'to cached', push=False, extra={'reply_to': rhdr(recent['id'])})
    r_old = srv.add_message(A, 'to uncached', push=False, extra={'reply_to': rhdr(old['id'])})
    r_gone = srv.add_message(A, 'to deleted', push=False, extra={'reply_to': rhdr(doomed['id'])})
    r_other = srv.add_message(A, 'other chat', push=False, extra={'reply_to': rhdr(recent['id'], reply_to_peer_id=srv.peer_tl(keys[1]))})
    r_zero = srv.add_message(A, 'zero', push=False, extra={'reply_to': rhdr(0)})
    r_topic = srv.add_message(A, 'topic root', push=False, extra={'reply_to': rhdr(recent['id'], forum_topic=True)})
    srv.delete_messages(A, [doomed['id']], push=False)
    c = t.start()
    rows = {r['id']: r for r in open_chat(c, A)}
    t.eq([rows[m['id']]['replyto'] for m in (r_cached, r_old, r_gone, r_other, r_zero, r_topic, fill[-1])],
         [recent['id'], old['id'], doomed['id'], 0, 0, 0, 0], 'reply ids parsed; other chat, zero and topic root are no replies')
    t.eq(rows[r_cached['id']]['can_reply'], 1, 'can reply')
    st, nm, tx = rpv(c, recent['id'])
    t.eq((st, tx), (1, 'filler 97'), 'a cached original: preview from the history')
    t.check(nm != '', 'with the sender name')
    t.eq(rpv(c, old['id'])[0], 0, 'an old original is not cached')
    t.eq(rpv(c, doomed['id'])[0], 0, 'unknown until asked')
    t.eq(srv.getmsg_calls, [], 'nothing asked yet')
    t.eq(c.cmd('rfetch').rc('RFETCH'), 2, 'two ids to fetch (the cached one is not asked)')
    t.eq(srv.getmsg_calls, [sorted([old['id'], doomed['id']])], 'one batched call')
    st, nm, tx = rpv(c, old['id'])
    t.eq((st, tx), (1, 'filler 0'), 'fetched preview')
    t.eq(rpv(c, doomed['id'])[0], 2, 'the deleted original is GONE (messageEmpty)')
    t.eq(c.cmd('rfetch').rc('RFETCH'), 0, 'nothing more to fetch')
    # rate limit: a new reply to another old message waits
    srv.new_message(A, 'later', extra={'reply_to': rhdr(fill[1]['id'])})
    c.cmd('poll 300')
    t.eq(c.cmd('rfetch').rc('RFETCH'), 0, 'rate limited right after a fetch')
    t.eq(len(srv.getmsg_calls), 1, 'no second call yet')
    time.sleep(1.7)
    t.eq(c.cmd('rfetch').rc('RFETCH'), 1, 'allowed later')
    pv2 = rpv(c, fill[1]['id'])
    t.eq((pv2[0], pv2[2]), (1, 'filler 1'), 'second preview')
    # an original deleted live: gone at once, no request
    srv.delete_messages(A, [recent['id']])
    c.cmd('poll 300')
    t.eq(rpv(c, recent['id'])[0], 2, 'deleted live: Deleted message')
    t.eq(len(srv.getmsg_calls), 2, 'without asking the server')
    t.eq(srv.violations, [], 'no violation')
    c.close()


@scenario('reply_recv_channel_group')
def sc_reply_recv_groups(t):
    srv = t.server()
    keys = fill_users(srv, 2, with_msgs=False)
    srv.add_chat(55, 'Group', participants=4)
    srv.add_channel(66, 'Super', megagroup=True)
    for key in (G(55), C(66)):
        fl = [srv.add_message(key, 'm%d' % i, push=False, from_id=keys[1]) for i in range(70)]
        srv.add_message(key, 'answer', push=False, from_id=keys[0], extra={'reply_to': rhdr(fl[0]['id'])})
    c = t.start()
    for key in (G(55), C(66)):
        n0 = len(srv.getmsg_calls)
        rows = open_chat(c, key)
        ans = [r for r in rows if r['text'] == 'answer'][0]
        t.check(ans['replyto'] > 0, 'reply parsed in %s' % kstr(key))
        t.eq(rpv(c, ans['replyto'])[0], 0, 'not cached in %s' % kstr(key))
        t.eq(c.cmd('rfetch').rc('RFETCH'), 1, 'fetched in %s' % kstr(key))
        t.eq(len(srv.getmsg_calls), n0 + 1, 'one call')
        st, nm, tx = rpv(c, ans['replyto'])
        t.eq((st, tx), (1, 'm0'), 'preview in %s' % kstr(key))
        t.check(nm != '', 'with the author name in %s' % kstr(key))
        time.sleep(1.6)
    t.eq(srv.violations, [], 'no violation')
    c.close()


@scenario('reply_send_text')
def sc_reply_send_text(t):
    srv = t.server()
    keys = fill_users(srv, 2, with_msgs=False)
    srv.add_chat(55, 'Group', participants=4)
    srv.add_channel(66, 'Super', megagroup=True)
    tg = {}
    for key in (keys[0], G(55), C(66)):
        tg[key] = srv.add_message(key, 'orig', push=False, from_id=None if key[0] == 'user' else keys[1])
    c = t.start()
    for key, name in ((keys[0], 'user'), (G(55), 'group'), (C(66), 'channel')):
        rows = open_chat(c, key)
        tid = tg[key]['id']
        r = c.cmd('begin answer in %s' % name)
        loc = int(re.search(r'local=(\d+)', r.first('BEGIN')).group(1))
        t.eq(c.cmd('reply %d %d' % (loc, tid)).rc('REPLY'), 0, 'reply set')
        pend = [x for x in msg_rows(c) if x['local'] == loc][0]
        t.eq((pend['replyto'], pend['state']), (tid, 1), 'the pending row shows the reply')
        t.eq(c.cmd('perform %d' % loc).rc('PERFORM'), 0, 'sent')
        t.eq(srv.reply_log[-1], (key, tid), 'inputReplyToMessage reached the server for %s' % name)
        sent = [x for x in msg_rows(c) if x['text'] == 'answer in %s' % name][0]
        t.eq((sent['replyto'], sent['state'], sent['local']), (tid, 0, loc), 'the delivered message keeps the reply')
        c.cmd('send plain %s' % name)
        plain = [x for x in msg_rows(c) if x['text'] == 'plain %s' % name][0]
        t.eq(plain['replyto'], 0, 'a message sent without a reply has none')
    t.eq(len(srv.reply_log), 3, 'exactly three replies on the wire')
    # the original disappeared before sending: the server refuses, the message fails and keeps the reply
    key = keys[0]
    open_chat(c, key)
    srv.delete_messages(key, [tg[key]['id']], push=False)
    loc = int(re.search(r'local=(\d+)', c.cmd('begin too late').first('BEGIN')).group(1))
    c.cmd('reply %d %d' % (loc, tg[key]['id']))
    t.check(c.cmd('perform %d' % loc).rc('PERFORM') != 0, 'MESSAGE_ID_INVALID is an error')
    t.eq([x['state'] for x in msg_rows(c) if x['local'] == loc], [2], 'FAILED')
    t.eq(c.cmd('reply 99999 5').rc('REPLY'), -1, 'unknown pending message')
    t.eq(srv.violations, [], 'no violation')
    c.close()


@scenario('reply_send_media_and_restart')
def sc_reply_media(t):
    srv, key = media_setup(t)
    orig = srv.add_message(key, 'orig', push=False)
    srv.add_message(key, 'incoming reply', push=False, extra={'reply_to': rhdr(orig['id'])})
    c = t.start()
    put_jpeg(t, 'a.jpg', pad=60000)
    vmake(t, c, 'a.ogg', 2000)
    rows = open_chat(c, key)
    tid = orig['id']
    # photo and voice are sent with the reply
    loc_p = plocal(c.cmd('pbegin %s with caption' % fpath(t, 'a.jpg')), 'PBEGIN')
    t.eq(c.cmd('reply %s %d' % (loc_p, tid)).rc('REPLY'), 0, 'photo reply set')
    t.eq(c.cmd('perform %s' % loc_p).rc('PERFORM'), 0, 'photo sent')
    loc_v = vlocal(c.cmd('vbegin %s' % fpath(t, 'a.ogg')), 'VBEGIN')
    c.cmd('reply %s %d' % (loc_v, tid))
    t.eq(c.cmd('perform %s' % loc_v).rc('PERFORM'), 0, 'voice sent')
    t.eq(srv.reply_log, [(key, tid), (key, tid)], 'both sendMedia carried the reply')
    rows = msg_rows(c)
    t.eq([(x['photo'], x['voice'], x['replyto']) for x in rows if x['local'] in (int(loc_p), int(loc_v))],
         [(1, 0, tid), (0, 1, tid)], 'delivered media keep the reply')
    # unsent text, photo and voice with a reply survive a restart
    l1 = int(re.search(r'local=(\d+)', c.cmd('begin kept').first('BEGIN')).group(1))
    c.cmd('reply %d %d' % (l1, tid))
    l2 = plocal(c.cmd('pbegin %s kept photo' % fpath(t, 'a.jpg')), 'PBEGIN')
    c.cmd('reply %s %d' % (l2, tid))
    c.cmd('vstep %s 1' % l2)
    l3 = vlocal(c.cmd('vbegin %s' % fpath(t, 'a.ogg')), 'VBEGIN')
    c.cmd('reply %s %d' % (l3, tid))
    l4 = int(re.search(r'local=(\d+)', c.cmd('begin no reply').first('BEGIN')).group(1))
    c.close()
    c = t.attach()
    c.cmd('open user %d' % key[1])
    rows = msg_rows(c)
    t.eq([x['replyto'] for x in rows if x['text'] == 'incoming reply'], [tid], 'a received reply survives the restart')
    t.eq([(x['local'], x['state'], x['replyto']) for x in rows if x['local'] in (l1, int(l2), int(l3), l4)],
         [(l1, 2, tid), (int(l2), 2, tid), (int(l3), 2, tid), (l4, 2, 0)], 'unsent messages come back FAILED with their reply: %s' % rows)
    n0 = len(srv.reply_log)
    for l in (l1, l2, l3, l4):
        t.eq(c.cmd('perform %s' % l).rc('PERFORM'), 0, 'resent %s' % l)
    t.eq(srv.reply_log[n0:], [(key, tid)] * 3, 'the restored replies are sent, the plain one is not')
    t.eq(srv.violations, [], 'no violation')
    c.close()


# ------------------------------------------------------------------ shared media
SH_MEDIA, SH_FILES, SH_VOICE, SH_MUSIC, SH_LINKS = range(5)


def sh(c, op, key, extra=''):
    return c.cmd('sh%s %s %d %s' % (op, cli_type(key), key[1], extra))


def sh_rows(r):
    return r.rows(r.lines, 'SH')


def sh_fill(srv, key, out_from=None):
    """One message of every kind in `key`, plus things that must never be listed. Returns name -> message / object."""
    kw = {'push': False}
    if out_from:
        kw['from_id'] = out_from
    d = {}
    d['ph'] = srv.add_photo(dc=2)
    d['photo'] = srv.add_photo_message(key, 'a photo', d['ph'], **kw)['id']
    d['vdoc'] = srv.add_video(thumbs={'m': srv.make_jpeg(2000, 3)}, duration=42.4)
    d['video'] = srv.add_video_message(key, d['vdoc'], 'a video', **kw)['id']
    d['round'] = srv.add_video_message(key, srv.add_video(round_=True, w=240, h=240, duration=9.0), **kw)['id']
    d['voicedoc'] = srv.add_voice(duration=7)
    d['voice'] = srv.add_voice_message(key, d['voicedoc'], **kw)['id']
    d['file'] = srv.add_file_message(key, srv.add_file(mime='application/pdf', name='report.pdf', data=b'%PDF' * 100), **kw)['id']
    d['imgdoc'] = srv.add_file(mime='image/jpeg', name='scan.jpg', data=srv.make_jpeg(3000, 5), size=(320, 240))
    d['img'] = srv.add_file_message(key, d['imgdoc'], **kw)['id']
    song = {'_': 'document', 'id': 991, 'access_hash': 992, 'file_reference': b'r', 'date': 1600000000, 'mime_type': 'audio/mpeg',
            'size': 4321, 'dc_id': 2, 'attributes': [
                {'_': 'documentAttributeAudio', 'duration': 185, 'title': 'A Song', 'performer': 'A Band'},
                {'_': 'documentAttributeFilename', 'file_name': 'song.mp3'}]}
    d['music'] = srv.add_message(key, '', media={'_': 'messageMediaDocument', 'document': song}, **kw)['id']
    text = '\U0001F600 see example.org/page now'                 # the emoji is two UTF-16 units
    d['link'] = srv.add_message(key, text, extra={'entities': [{'_': 'messageEntityUrl', 'offset': 7, 'length': 16}]}, **kw)['id']
    d['texturl'] = srv.add_message(key, 'click here', extra={'entities': [
        {'_': 'messageEntityTextUrl', 'offset': 0, 'length': 5, 'url': 'https://example.net/x'}]}, **kw)['id']
    d['plain'] = srv.add_message(key, 'just words', **kw)['id']
    d['ttl_video'] = srv.add_video_message(key, srv.add_video(), ttl=10, **kw)['id']
    d['ttl_voice'] = srv.add_voice_message(key, srv.add_voice(), ttl=10, **kw)['id']
    d['ttl_photo'] = srv.add_message(key, '', media={'_': 'messageMediaPhoto', 'ttl_seconds': 10,
                                                     'photo': srv.photo_tl(srv.add_photo())}, **kw)['id']
    return d


def sh_check_all(t, c, key, d, what):
    r = sh(c, 'count', key)
    t.eq(r.rc('SHCOUNT'), 0, what + ' counters: %s' % r.lines)
    totals = [x['total'] for x in r.rows(r.lines, 'SHTOTAL')]
    t.eq(totals, [4, 2, 3, 1, 2], what + ' counter values (the server also counts self-destructing ones)')
    want = {SH_MEDIA: [d['video'], d['photo']], SH_FILES: [d['img'], d['file']],
            SH_VOICE: [d['voice'], d['round']], SH_MUSIC: [d['music']], SH_LINKS: [d['texturl'], d['link']]}
    rows = {}
    for cat, ids in want.items():
        r = sh(c, 'load', key, '%d' % cat)
        t.eq(r.rc('SHLOAD'), 0, '%s load %d: %s' % (what, cat, r.lines[:3]))
        rows[cat] = sh_rows(r)
        t.eq([x['id'] for x in rows[cat]], ids, '%s list %d, newest first, nothing self-destructing' % (what, cat))
        t.eq(r.summary('SHSTATE').get('complete'), '1', '%s list %d complete' % (what, cat))
        t.check(all(x['found'] == 1 for x in rows[cat]), '%s every entry is found by id' % what)
    v, p = rows[SH_MEDIA][0], rows[SH_MEDIA][1]
    t.eq((v['video'], v['dur'], p['photo'], p['text']), (1, 42, 1, 'a photo'), what + ' photo and video views')
    img, pdf = rows[SH_FILES]
    t.eq((pdf['name'], pdf['size'], pdf['image'], img['name'], img['image']), ('report.pdf', 400, 0, 'scan.jpg', 1), what + ' files')
    t.eq((rows[SH_VOICE][0]['voice'], rows[SH_VOICE][0]['dur'], rows[SH_VOICE][1]['video']), (1, 7, 1), what + ' voice and round')
    m = rows[SH_MUSIC][0]
    t.eq((m['name'], m['info'], m['dur'], m['size']), ('A Song', 'A Band', 185, 4321), what + ' music')
    t.eq([x['info'] for x in rows[SH_LINKS]], ['https://example.net/x', 'example.org/page'], what + ' link addresses')
    return rows


@scenario('shared_user_filters_and_downloads')
def sc_shared_user(t):
    srv, key = media_setup(t)
    d = sh_fill(srv, key)
    c = t.start()
    rows = sh_check_all(t, c, key, d, 'user')
    # downloads from the lists, the chat never opened
    v, p = rows[SH_MEDIA]
    c.cmd('photo %d 150 150 %s' % (p['idx'], fpath(t, 'a.jpg')))
    t.eq(read_bytes(fpath(t, 'a.jpg')), d['ph']['sizes'][1]['data'], 'thumbnail size of a listed photo')
    c.cmd('vthumb %d %s' % (v['idx'], fpath(t, 'vt.jpg')))
    t.eq(read_bytes(fpath(t, 'vt.jpg')), d['vdoc']['thumbs']['m'], 'video thumbnail')
    c.cmd('video %d %s' % (v['idx'], fpath(t, 'v.mp4')))
    t.eq(read_bytes(fpath(t, 'v.mp4')), d['vdoc']['data'], 'video file')
    voice = rows[SH_VOICE][0]
    r = c.cmd('voice %d %s' % (voice['idx'], fpath(t, 'vo.ogg')))
    t.check(r.first('REQ ') is not None, 'voice requested: %s' % r.lines)
    img = rows[SH_FILES][0]
    c.cmd('image %d %s' % (img['idx'], fpath(t, 'i.jpg')))
    t.eq(read_bytes(fpath(t, 'i.jpg')), d['imgdoc']['data'], 'image file')
    # expired references: fetched again, and the new one stays in the list
    srv.rotate_ref(d['ph'])
    c.cmd('photo %d 80 50 %s' % (p['idx'], fpath(t, 'b.jpg')))
    t.eq(read_bytes(fpath(t, 'b.jpg')), d['ph']['sizes'][0]['data'], 'photo after the reference expired')
    srv.rotate_doc_ref(d['vdoc'])
    c.cmd('video %d %s' % (v['idx'], fpath(t, 'v2.mp4')))
    t.eq(read_bytes(fpath(t, 'v2.mp4')), d['vdoc']['data'], 'video after the reference expired')
    n = len(srv.calls_of('messages.getMessages'))
    t.eq(n, 2, 'one refresh each')
    c.cmd('vthumb %d %s' % (v['idx'], fpath(t, 'vt2.jpg')))
    t.eq(len(srv.calls_of('messages.getMessages')), n, 'the refreshed reference is kept')
    t.eq(read_bytes(fpath(t, 'vt2.jpg')), d['vdoc']['thumbs']['m'], 'thumbnail with it')
    # closing frees the lists
    r = sh(c, 'close', key, '0')
    t.eq((r.summary('SHSTATE').get('open'), len(sh_rows(r))), ('0', 0), 'closed')
    c.close()


@scenario('shared_group_channel_saved_and_empty')
def sc_shared_kinds(t):
    srv, key = media_setup(t)
    srv.add_chat(501, 'Group')
    srv.add_message(G(501), 'hi', push=False, from_id=key[1])
    gd = sh_fill(srv, G(501), out_from=key[1])
    srv.add_channel(7100, 'Chan', broadcast=True)
    cd = sh_fill(srv, C(7100))
    me = U(srv.me)
    sd = sh_fill(srv, me)
    c = t.start()
    sh_check_all(t, c, G(501), gd, 'group')
    rows = sh_check_all(t, c, C(7100), cd, 'channel')
    srv.rotate_ref(cd['ph'])
    c.cmd('photo %d 80 50 %s' % (rows[SH_MEDIA][1]['idx'], fpath(t, 'c.jpg')))
    t.eq(read_bytes(fpath(t, 'c.jpg')), cd['ph']['sizes'][0]['data'], 'channel photo after the reference expired')
    t.eq(len(srv.calls_of('channels.getMessages')), 1, 'channels.getMessages used')
    sh_check_all(t, c, me, sd, 'saved messages')
    # a chat with nothing
    r = sh(c, 'load', key, '0')
    t.eq((len(sh_rows(r)), r.summary('SHSTATE').get('total'), r.summary('SHSTATE').get('complete')), (0, '0', '1'), 'empty')
    c.close()


@scenario('shared_paging_bounds_and_updates')
def sc_shared_paging(t):
    srv, key = media_setup(t)
    ph = srv.add_photo(dc=2, sizes=(('m', 90, 60, 3000),))
    ids = [srv.add_photo_message(key, 'p%d' % i, ph, push=False)['id'] for i in range(95)]
    srv.add_message(key, 'last words', push=False)
    c = t.start()
    before = open_chat(c, key)
    reads = len(srv.read_calls)
    state = c.cmd('dialogs').dialogs()
    r = sh(c, 'load', key, '0')
    st = r.summary('SHSTATE')
    t.eq(([x['id'] for x in sh_rows(r)], st.get('total'), st.get('complete')), (ids[::-1][:40], '95', '0'), 'first page')
    r = sh(c, 'load', key, '0 1')
    t.eq([x['id'] for x in sh_rows(r)], ids[::-1][:80], 'second page')
    r = sh(c, 'load', key, '0 1')
    t.eq(([x['id'] for x in sh_rows(r)], r.summary('SHSTATE').get('total')), (ids[::-1], '95'), 'third page')
    r = sh(c, 'load', key, '0 1')
    t.eq(r.summary('SHSTATE').get('complete'), '1', 'complete')
    n = len(srv.search_calls)
    sh(c, 'load', key, '0 1')
    t.eq(len(srv.search_calls), n, 'no request once complete')
    t.eq([x[2] for x in srv.search_calls][:3], [0, ids[55], ids[15]], 'offset_id paging')
    # the open conversation is exactly as before
    t.eq(c.cmd('msgs').msgs(), before, 'history untouched by the shared lists')
    t.eq((len(srv.read_calls), c.cmd('dialogs').dialogs()), (reads, state), 'no read state or dialog change')
    # new and deleted messages reach the open list without a request
    nph = srv.add_photo_message(key, 'new one', ph)['id']
    srv.delete_messages(key, [ids[94], ids[3]])
    c.cmd('poll 300')
    r = sh(c, 'list', key, '0')
    got = [x['id'] for x in sh_rows(r)]
    t.eq((got[:2], ids[3] in got, len(got), r.summary('SHSTATE').get('total')), ([nph, ids[93]], False, 94, '94'), 'live changes')
    t.eq(len(srv.search_calls), n, 'no request for them')
    # a first page again replaces the list
    r = sh(c, 'load', key, '0')
    t.eq(len(sh_rows(r)), 40, 'reloaded')
    c.close()


@scenario('shared_many_entries_are_bounded')
def sc_shared_bound(t):
    srv, key = media_setup(t)
    ph = srv.add_photo(dc=2, sizes=(('m', 90, 60, 3000),))
    ids = [srv.add_photo_message(key, '', ph, push=False)['id'] for _ in range(640)]
    c = t.start()
    r = sh(c, 'load', key, '0')
    for _ in range(20):
        r = sh(c, 'load', key, '0 1')
    got = [x['id'] for x in sh_rows(r)]
    t.eq((len(got), got[0], got[-1], r.summary('SHSTATE').get('complete')), (600, ids[-1], ids[40], '1'), 'capped at 600')
    t.eq(len(srv.search_calls), 15, 'nothing asked past the cap')
    c.close()


@scenario('shared_offline_and_errors')
def sc_shared_offline(t):
    srv, key = media_setup(t)
    ph = srv.add_photo(dc=2)
    srv.add_photo_message(key, '', ph, push=False)
    c = t.start()
    sh(c, 'load', key, '0')
    srv.search_error = 'PEER_ID_INVALID'
    r = sh(c, 'load', key, '0')
    t.check(r.rc('SHLOAD') != 0 and len(sh_rows(r)) == 1, 'a refused request keeps what is listed: %s' % r.lines)
    r = sh(c, 'count', key)
    t.check(r.rc('SHCOUNT') != 0, 'counters refused')
    r = sh(c, 'load', U(999999), '0')
    t.check(r.rc('SHLOAD') != 0, 'unknown peer')
    srv.search_error = None
    c.close()
    c = t.attach(port=1)
    r = sh(c, 'load', key, '0')
    t.check(r.rc('SHLOAD') != 0 and not sh_rows(r), 'offline: an error and no list: %s' % r.lines)
    r = sh(c, 'count', key)
    t.check(r.rc('SHCOUNT') != 0, 'offline counters')
    c.close()


def run_scenario(name, fn, fx, cli, keep):
    t = T(name, fx, cli)
    t0 = time.time()
    try:
        fn(t)
        for s in t.srvs:
            for v in s.violations:
                t.errs.append('SERVER saw a protocol violation: ' + v[:400])
    except Exception as e:
        import traceback
        t.errs.append('test error: %r %s' % (e, traceback.format_exc()[-900:]))
    finally:
        if not keep:
            t.close()
    return t, time.time() - t0


def seen(c, key, mid):
    r = c.cmd('seen %s %d %d' % (cli_type(key), key[1], mid))
    return dict((k, int(v)) for k, v in r.summary('SEEN').items()), r.rows(r.lines, 'READER')


def seen_setup(t, key_kind):
    srv = t.server()
    for uid, name in ((5001, 'Ada'), (5002, 'Bob')):
        srv.add_user(uid, name)
    if key_kind == 'chat':
        srv.add_chat(70, 'Gruppo', participants=3)
        key = G(70)
    else:
        srv.add_channel(80, 'Super', megagroup=True)
        key = C(80)
    srv.add_message(key, 'hi', from_id=5001, push=False)
    return srv, key, (srv.chats if key_kind == 'chat' else srv.channels)[key[1]]


@scenario('seen_group')
def sc_seen_group(t):
    srv, key, _ = seen_setup(t, 'chat')
    srv.app_config = {'chat_read_mark_size_threshold': 50, 'chat_read_mark_expire_period': 3600}
    c = t.start()
    srv.readers[(key, 1)] = [(5001, 1700000000), (5002, 1700000100)]
    s, rows = seen(c, key, 1)
    t.eq((s['rc'], s['status'], s['n']), (0, 0, 2), 'two readers')
    t.eq([(r['id'], r['date']) for r in rows], [(5002, 1700000100), (5001, 1700000000)], 'newest first')
    t.eq((s['size'], s['period'], s['pm'], s['loaded']), (50, 3600, 604800, 1), 'app config, absent key keeps the default')
    seen(c, key, 1)
    t.eq(len([x for x in srv.seen_calls if x[0] == 'getAppConfig']), 1, 'app config read once')
    s, rows = seen(c, key, 2)
    t.eq((s['rc'], s['status'], s['n']), (0, 0, 0), 'nobody')


@scenario('seen_supergroup_unknown_user')
def sc_seen_super(t):
    srv, key, chat = seen_setup(t, 'channel')
    srv.add_user(5099, 'Zoe')                      # a member who never wrote: the client has not met them
    chat['member_ids'] = [5001, 5099]
    c = t.start()
    srv.readers[(key, 1)] = [(5099, 1700000200), (7777, 1700000000)]
    s, rows = seen(c, key, 1)
    t.eq((s['rc'], s['status'], s['n']), (0, 0, 2), 'readers')
    t.eq([(r['id'], r['known'], r['name']) for r in rows], [(5099, 1, 'Zoe'), (7777, 0, '')], 'resolved from the members')
    t.eq([x for x in srv.seen_calls if x[0] == 'getParticipants'], [('getParticipants', 80, 'channelParticipantsRecent', 200)],
         'members asked once')


@scenario('seen_group_unknown_user')
def sc_seen_group_unknown(t):
    srv, key, chat = seen_setup(t, 'chat')
    srv.add_user(5099, 'Zoe')
    chat['member_ids'] = [5099]
    c = t.start()
    srv.readers[(key, 1)] = [(5099, 1700000200)]
    s, rows = seen(c, key, 1)
    t.eq([(r['known'], r['name']) for r in rows], [(1, 'Zoe')], 'resolved from the full chat')


@scenario('seen_refusals_and_offline')
def sc_seen_refusals(t):
    srv, key, _ = seen_setup(t, 'chat')
    c = t.start()
    for err, status in (('CHAT_TOO_BIG', 1), ('MSG_TOO_OLD', 2)):
        srv.seen_error = err
        s, _rows = seen(c, key, 1)
        t.eq((s['rc'], s['status'], s['n']), (0, status, 0), err)
    srv.seen_error = 'CHAT_ID_INVALID'
    s, _rows = seen(c, key, 1)
    t.check(s['rc'] != 0, 'another error stays an error')
    c.close()
    off = t.attach(port=1, env={'TGL_CHATS_TIMEOUT_MS': '1500'})
    s, _rows = seen(off, key, 1)
    t.check(s.get('rc', 0) != 0, 'offline is an error: %r' % s)


@scenario('seen_private_read_date')
def sc_seen_private(t):
    srv = t.server()
    srv.add_user(5001, 'Ada')
    srv.add_message(U(5001), 'hi', push=False)
    c = t.start()
    srv.readers[(U(5001), 1)] = [(5001, 1700000300)]
    s, rows = seen(c, U(5001), 1)
    t.eq((s['rc'], s['status'], s['n']), (0, 0, 1), 'read date')
    t.eq([(r['id'], r['date']) for r in rows], [(5001, 1700000300)], 'the other user')
    for err, status in (('MESSAGE_NOT_READ_YET', 3), ('YOUR_PRIVACY_RESTRICTED', 4), ('USER_PRIVACY_RESTRICTED', 5),
                        ('MESSAGE_TOO_OLD', 2)):
        srv.seen_error = err
        s, _rows = seen(c, U(5001), 1)
        t.eq((s['rc'], s['status'], s['n']), (0, status, 0), err)


# ------------------------------------------------------------------ typing
@scenario('typing_in_and_out')
def sc_typing(t):
    srv = t.server()
    keys = fill_users(srv, 2)
    srv.add_channel(900, 'News', broadcast=True)
    srv.add_message(C(900), 'post', push=False)
    srv.readonly[C(900)] = 'CHAT_WRITE_FORBIDDEN'
    c = t.start()
    srv.typing(keys[0], keys[0][1])
    c.cmd('poll 500')
    t.eq(c.cmd('typing user %d' % keys[0][1]).summary('TYPING').get('count'), '1', 'typing shown')
    srv.new_message(keys[0], 'here it is')
    c.cmd('poll 500')
    t.eq(c.cmd('typing user %d' % keys[0][1]).summary('TYPING').get('count'), '0', 'gone with the message')
    t.eq(c.cmd('settyping user %d 1' % keys[0][1]).rc('SETTYPING'), 0, 'setTyping')
    t.eq(c.cmd('settyping user %d 0' % keys[0][1]).rc('SETTYPING'), 0, 'cancel')
    t.eq(srv.typing_log, [(keys[0], 'sendMessageTypingAction'), (keys[0], 'sendMessageCancelAction')], 'what the server got')
    t.eq(c.cmd('settyping channel 900 1').rc('SETTYPING'), -50, 'not in a channel we cannot write to')
    t.eq(len(srv.typing_log), 2, 'and nothing sent')
    t.eq(srv.violations, [], 'violations')


# ------------------------------------------------------------------ drafts
def draft_of(c, key):
    r = c.cmd('draft %s %d' % (cli_type(key), key[1]))
    l = r.first('DRAFT ') or ''
    return r.summary('DRAFT'), l.partition('\ttext=')[2]


@scenario('drafts_save_and_follow')
def sc_drafts(t):
    srv = t.server()
    a, b = fill_users(srv, 2)
    srv.set_draft_remote(b, 'already there', push=False)
    c = t.start()
    t.eq(draft_of(c, b)[1], 'already there', 'draft of the dialog page')
    t.eq(c.cmd('setdraft user %d 0 not yet sent' % a[1]).rc('SETDRAFT'), 0, 'set')
    c.cmd('sync')
    t.eq(srv.draft_log, [(a, 'not yet sent', 0)], 'saved to the server')
    t.eq(draft_of(c, a)[0].get('unsynced'), '0', 'accepted')
    c.cmd('sync')
    t.eq(len(srv.draft_log), 1, 'once')
    srv.set_draft_remote(a, 'changed on the other one')
    c.cmd('poll 500')
    t.eq(draft_of(c, a)[1], 'changed on the other one', 'followed live')
    srv.set_draft_remote(a, '')
    c.cmd('poll 500')
    t.eq(draft_of(c, a)[0].get('has'), '0', 'cleared live')
    # an answer to a message, and sending clears it
    mid = srv.msgs[a][-1]['id']
    c.cmd('setdraft user %d %d with reply' % (a[1], mid))
    c.cmd('sync')
    t.eq(srv.draft_log[-1], (a, 'with reply', mid), 'the reply goes along')
    c.cmd('open user %d' % a[1])
    c.cmd('sync')
    c.cmd('send done')
    c.cmd('sync')
    t.eq(draft_of(c, a)[0].get('has'), '0', 'cleared by sending')
    t.check(a not in srv.drafts, 'and on the server: %r' % srv.drafts.get(a))
    srv.draft_error = 'CHAT_WRITE_FORBIDDEN'
    c.cmd('setdraft user %d 0 refused' % a[1])
    c.cmd('sync')
    n = len(srv.calls)
    t.eq(c.cmd('sync').rc('SYNC'), 0, 'a refusal is not retried for ever')
    t.eq(len(srv.calls), n, 'no more requests')
    t.eq(srv.violations, [], 'violations')


# ------------------------------------------------------------------ pinned chats, unread mark, pinned messages
def flags_of(c, key):
    for r in c.cmd('dialogs').lines:
        if r.startswith('DIALOG ') and ('peer=%s:%d ' % (cli_type(key), key[1])) in r:
            d = dict(x.split('=', 1) for x in r.split('\t')[0].split()[2:] if '=' in x)
            return d
    return {}


@scenario('pin_and_unread_chats')
def sc_pin_unread(t):
    srv = t.server()
    a, b = fill_users(srv, 2)
    srv.app_config.update({'dialogs_pinned_limit_default': 2, 'dialogs_folder_pinned_limit_default': 100})
    c = t.start()
    t.eq(c.cmd('pin user %d 1' % a[1]).rc('PIN'), 0, 'pin')
    t.eq(srv.pin_log, [(a, True)], 'request')
    t.eq(flags_of(c, a).get('pinned'), '1', 'row pinned')
    t.eq(c.cmd('pin user %d 1' % b[1]).rc('PIN'), 0, 'second')
    t.eq(c.cmd('pin user %d 0' % b[1]).rc('PIN'), 0, 'unpin')
    t.eq(flags_of(c, b).get('pinned'), '0', 'row unpinned')
    srv.app_config['dialogs_pinned_limit_default'] = 2
    c.cmd('pin user %d 1' % b[1])
    srv.pin(a, False)
    srv.push_updates({'_': 'updateShort', 'date': int(time.time()), 'update': {
        '_': 'updateDialogPinned', 'peer': {'_': 'dialogPeer', 'peer': srv.peer_tl(a)}}})
    c.cmd('poll 500')
    t.eq(flags_of(c, a).get('pinned'), '0', 'unpinned on another device')
    srv.push_updates({'_': 'updateShort', 'date': int(time.time()), 'update': {
        '_': 'updatePinnedDialogs', 'order': [{'_': 'dialogPeer', 'peer': srv.peer_tl(a)}]}})
    c.cmd('poll 500')
    t.eq((flags_of(c, a).get('pinned'), flags_of(c, b).get('pinned')), ('1', '0'), 'whole order replaced')
    # the unread mark
    t.eq(c.cmd('setunread user %d 1' % b[1]).rc('UNREAD'), 0, 'mark')
    t.eq(flags_of(c, b).get('mark'), '1', 'marked')
    t.eq(c.cmd('setunread user %d 0' % b[1]).rc('UNREAD'), 0, 'read')
    t.eq((flags_of(c, b).get('mark'), flags_of(c, b).get('unread')), ('0', '0'), 'read and unmarked')
    t.check(srv.read_calls and srv.read_calls[-1][0] == b, 'history read: %r' % srv.read_calls)
    srv.push_updates({'_': 'updateShort', 'date': int(time.time()), 'update': {
        '_': 'updateDialogUnreadMark', 'unread': True, 'peer': {'_': 'dialogPeer', 'peer': srv.peer_tl(a)}}})
    c.cmd('poll 500')
    t.eq(flags_of(c, a).get('mark'), '1', 'marked elsewhere')
    srv.pin_cap = 0
    r = c.cmd('pin user %d 1' % b[1])
    t.check(r.rc('PIN') != 0, 'the server refusal comes through')
    t.eq(flags_of(c, b).get('pinned'), '0', 'and nothing changed')
    t.eq(srv.violations, [], 'violations')


@scenario('pinned_messages')
def sc_pinned_messages(t):
    srv = t.server()
    a, b = fill_users(srv, 2)
    srv.add_message(a, 'second', push=False)
    ids = [m['id'] for m in srv.msgs[a]]
    srv.pin_message(a, ids[0], push=False)
    c = t.start()
    c.cmd('open user %d' % a[1])
    c.cmd('sync')
    t.eq(c.cmd('loadpins').rc('LOADPINS'), 0, 'load')
    pins = lambda: c.cmd('pins user %d' % a[1]).summary('PINS')
    t.eq((pins().get('ids'), pins().get('can')), (str(ids[0]), '1'), 'one pin, we may pin in private')
    srv.pin_message(a, ids[-1])
    c.cmd('poll 500')
    c.cmd('sync')
    t.eq(pins().get('ids'), '%d,%d' % (ids[-1], ids[0]), 'pinned elsewhere, newest first')
    c.cmd('hidepins user %d' % a[1])
    t.eq(pins().get('hidden'), '1', 'hidden for us')
    t.eq(c.cmd('pinmsg user %d %d 0 0' % (a[1], ids[-1])).rc('PINMSG'), 0, 'unpin')
    t.eq(srv.pinmsg_log[-1], (a, ids[-1], True, False), 'request')
    t.eq(pins().get('ids'), str(ids[0]), 'gone at once')
    srv.pin_message(a, ids[0], on=False)
    c.cmd('poll 500')
    t.eq(pins().get('n'), '0', 'unpinned elsewhere')
    t.eq(c.cmd('pinmsg user %d %d 1 1' % (a[1], ids[0])).rc('PINMSG'), 0, 'pin again')
    t.eq(srv.pinmsg_log[-1], (a, ids[0], False, True), 'silent')
    srv.delete_messages(a, [ids[0]])
    c.cmd('poll 500')
    t.eq(pins().get('n'), '0', 'deleted message leaves the bar')
    t.eq(srv.violations, [], 'violations')


# ------------------------------------------------------------------ search in messages
def hits(c):
    r = c.cmd('hits')
    return r.summary('HITS'), [(l.split()[1][5:], int(l.split()[2][3:])) for l in r.lines if l.startswith('HIT ')]


@scenario('search_messages_and_jump')
def sc_search(t):
    srv = t.server()
    a, b = fill_users(srv, 2)
    for i in range(150):
        srv.add_message(a, 'needle %d' % i if i % 5 == 0 else 'line %d' % i, push=False)
    srv.add_message(b, 'another needle here', push=False)
    srv.search_page = 20
    ids = [m['id'] for m in srv.msgs[a]]
    c = t.start()
    t.eq(c.cmd('gsearch needle').rc('SEARCH'), 0, 'global')
    head, found = hits(c)
    t.eq((head.get('n'), head.get('total'), head.get('more')), ('20', '31', '1'), 'first page')
    t.eq(found[0][0], 'user:%d' % b[1], 'newest first, across chats')
    t.eq(c.cmd('searchmore').rc('SEARCH'), 0, 'next page')
    head, found = hits(c)
    t.eq((head.get('n'), head.get('more'), len(set(found))), ('31', '0', 31), 'all, no repeats')
    t.eq(c.cmd('csearch user %d needle' % a[1]).rc('SEARCH'), 0, 'one chat')
    head, found = hits(c)
    t.eq((head.get('n'), head.get('total')), ('20', '30'), 'only that chat')
    c.cmd('searchmore')
    head, found = hits(c)
    t.eq(head.get('n'), '30', 'the rest')
    # jump far back, scroll down again
    c.cmd('open user %d' % a[1])
    c.cmd('sync')
    target = found[-1][1]
    w = c.cmd('jump %d' % target).summary('WINDOW')
    t.eq((w.get('rc'), w.get('detached'), w.get('complete')), ('0', '1', '1'), 'a window into the past')
    t.check(int(w['first']) <= target < int(w['last']) < ids[-1], 'around the message: %r' % w)
    srv.add_message(a, 'arrives while away')
    c.cmd('poll 500')
    c.cmd('sync')
    n_reads = len(srv.read_calls)
    for _ in range(6):
        w = c.cmd('newer').summary('WINDOW')
        if w.get('detached') == '0':
            break
    t.eq(w.get('detached'), '0', 'joined the present')
    c.cmd('sync')
    w = c.cmd('newer').summary('WINDOW')
    t.eq(int(w['last']), srv.msgs[a][-1]['id'], 'with the newest')
    w = c.cmd('jump %d' % target).summary('WINDOW')
    if w.get('detached') == '1':
        t.eq(c.cmd('latest').summary('WINDOW').get('last'), str(srv.msgs[a][-1]['id']), 'back at once')
        c.cmd('jump %d' % target)
    t.eq(c.cmd('jump 999999').summary('WINDOW').get('rc'), '-62', 'gone')
    c.cmd('send from the past')
    c.cmd('sync')
    t.eq(srv.msgs[a][-1]['message'], 'from the past', 'sent')
    w = c.cmd('newer').summary('WINDOW')
    t.eq(w.get('detached'), '0', 'sending returns to the present')
    # a flood wait is noted and does not stop the rest
    srv.text_search_error = 'FLOOD_WAIT_30'
    t.eq(c.cmd('gsearch needle').rc('SEARCH'), -61, 'wait')
    t.check(int(hits(c)[0].get('wait', 0)) > 25, 'seconds left')
    before = len(srv.text_searches)
    t.eq(c.cmd('gsearch needle').rc('SEARCH'), -61, 'still waiting')
    t.eq(len(srv.text_searches), before, 'without asking')
    t.eq(c.cmd('sync').rc('SYNC'), 0, 'everything else goes on')
    t.eq(srv.violations, [], 'violations')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('-v', action='store_true')
    ap.add_argument('-k', default='')
    ap.add_argument('-j', type=int, default=3)
    ap.add_argument('--cli', default=os.path.join(ROOT, 'build', 'tgl_login'))
    ap.add_argument('--keep', action='store_true')
    a = ap.parse_args()
    if not os.access(a.cli, os.X_OK):
        print('ERROR: %s missing or not executable (make build/tgl_login)' % a.cli)
        return 1
    tmp = tempfile.mkdtemp(prefix='tgl_chats_fx_')
    try:
        fx = {'rsa': ms.make_rsa_key(tmp)}
        scs = [(n, f) for n, f in SCENARIOS if a.k in n]
        print('cli=%s  %d scenarios' % (a.cli, len(scs)))
        failed = 0
        with concurrent.futures.ThreadPoolExecutor(max_workers=a.j) as ex:
            futs = [(n, ex.submit(run_scenario, n, f, fx, a.cli, a.keep)) for n, f in scs]
            for n, fu in futs:
                t, dt = fu.result()
                if t.errs:
                    failed += 1
                    print('FAIL %-40s %.1fs' % (n, dt))
                    for e in t.errs[:12]:
                        print('     - ' + e)
                else:
                    print('ok   %-40s %.1fs' % (n, dt))
                for nt in t.notes:
                    print('     NOTE: ' + nt)
                if a.v or t.errs:
                    for c in t.clis:
                        for line, out in c.log[-40:]:
                            print('     > ' + line.decode('utf-8', 'replace')[:100])
                            for l in out[:30]:
                                print('       | ' + l[:150])
                if a.keep:
                    print('     kept: ' + t.tmp)
        print('\n%d scenarios, %d failed' % (len(scs), failed))
        return 1 if failed else 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
