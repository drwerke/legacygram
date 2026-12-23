#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""End-to-end tests of build/tgl_login against the fake multi-DC login server (tests/login_server.py).

Usage: python3 tests/test_login.py [-v] [-k substring] [-j N] [--cli PATH]
Exit 0 if every scenario passes, 1 otherwise.

CLI contract (host/tgl_login.c):
  tgl_login --host 127.0.0.1 --port P --key-file F --store DIR --no-poll CMD     (DC n at port P+n)
  CMD login: one answer per stdin line; prints PROMPT/STATE/CODE/PWHINT/RPCERR/ERR/USER lines.
  CMD status | logout | reset.   Exit codes: status ERR -21 -> 3, ERR -22 -> 4, login EOF or 5 errors -> 1.
"""
import argparse
import base64
import concurrent.futures
import hashlib
import os
import queue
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

SAN = re.compile(r'Sanitizer|runtime error|Segmentation|Aborted|core dumped')
PHONE = '393331234567'
SCENARIOS = []


def scenario(name):
    def deco(fn):
        SCENARIOS.append((name, fn))
        return fn
    return deco


# ------------------------------------------------------------------ process handling
class Result:
    def __init__(self):
        self.lines, self.err, self.rc, self.timed_out, self.elapsed = [], '', None, False, 0.0
        self.prompts = []

    def grep(self, rx):
        return [m for m in (re.search(rx, l) for l in self.lines) if m]

    def has(self, rx):
        return bool(self.grep(rx))

    def user(self):
        for l in self.lines:
            m = re.match(r'^USER id=(-?\d+) first=(.*) last=(.*) username=(.*) phone=(.*)$', l)
            if m:
                return m.groups()
        return None

    def state(self):
        st = [l for l in self.lines if l.startswith('STATE ')]
        return st[-1] if st else None

    def text(self):
        return '\n'.join(self.lines) + '\n' + self.err


class T:
    def __init__(self, name, fx, cli):
        self.name, self.fx, self.cli = name, fx, cli
        self.errs, self.notes, self.runs, self.srvs = [], [], [], []
        self.tmp = tempfile.mkdtemp(prefix='tgl_login_')
        self.store = os.path.join(self.tmp, 'store')
        os.mkdir(self.store)
        self.srv = None
        self.secrets = []

    def close(self):
        for s in self.srvs:
            s.stop()
        shutil.rmtree(self.tmp, ignore_errors=True)

    def check(self, cond, msg):
        if not cond:
            self.errs.append(msg)
        return cond

    def server(self, accounts=True, **kw):
        fx = self.fx
        api_id = 1000000 + int.from_bytes(os.urandom(2), 'big')
        s = ls.LoginServer(fx['rsa'], api_id, os.urandom(16).hex())
        for k, v in kw.items():
            setattr(s, k, v)
        if accounts:
            s.std = s.add_account(PHONE, home=2)
        s.start()
        self.srvs.append(s)
        self.srv = s
        self.secrets += [('api_hash', s.api_hash)]
        return s

    def account(self, phone=PHONE, **kw):
        a = self.srv.add_account(phone, **kw)
        if a.password:
            self.secrets.append(('password', a.password))
        self.secrets.append(('code', a.code))
        return a

    def snap(self):
        out = {}
        for d, _, fs in os.walk(self.store):
            for f in fs:
                p = os.path.join(d, f)
                with open(p, 'rb') as fh:
                    out[os.path.relpath(p, self.store)] = hashlib.sha256(fh.read()).hexdigest()
        return out

    def files(self, prefix):
        return sorted(os.path.join(self.store, f) for f in os.listdir(self.store) if f.startswith(prefix))

    def run(self, cmd, answers=None, timeout=60, delay=0.0, srv=None):
        srv = srv or self.srv
        if isinstance(answers, dict):
            d = {k: list(v) for k, v in answers.items()}

            def answerer(kind, res):
                lst = d.get(kind)
                if not lst:
                    return None
                it = lst.pop(0)
                return it(res) if callable(it) else it
        else:
            answerer = answers or (lambda kind, res: None)
        argv = [self.cli, '--host', '127.0.0.1', '--port', str(srv.base), '--key-file', self.fx['rsa']['keyfile'],
                '--store', self.store, '--no-poll', cmd]
        env = dict(os.environ, TGL_API_ID=str(srv.api_id), TGL_API_HASH=srv.api_hash)
        res = Result()
        t0 = time.time()
        p = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                             env=env, cwd=ROOT)
        q = queue.Queue()
        errbuf = []

        def rd_out():
            for raw in p.stdout:
                q.put(raw.decode('utf-8', 'replace').rstrip('\n'))
            q.put(None)

        def rd_err():
            errbuf.append(p.stderr.read())
        threading.Thread(target=rd_out, daemon=True).start()
        te = threading.Thread(target=rd_err, daemon=True)
        te.start()
        stdin_open = True
        if cmd != 'login':
            p.stdin.close()
            stdin_open = False
        deadline = t0 + timeout
        while True:
            try:
                line = q.get(timeout=max(0.05, deadline - time.time()))
            except queue.Empty:
                if time.time() >= deadline:
                    res.timed_out = True
                    p.kill()
                    break
                continue
            if line is None:
                break
            res.lines.append(line)
            if line.startswith('PROMPT '):
                kind = line.split()[1]
                res.prompts.append(kind)
                ans = answerer(kind, res)
                if delay:
                    time.sleep(delay)
                if stdin_open:
                    try:
                        if ans is None:
                            p.stdin.close()
                            stdin_open = False
                        else:
                            p.stdin.write((ans + '\n').encode('utf-8'))
                            p.stdin.flush()
                    except (BrokenPipeError, OSError):
                        stdin_open = False
        try:
            res.rc = p.wait(timeout=10)
        except subprocess.TimeoutExpired:
            p.kill()
            res.rc = p.wait()
            res.timed_out = True
        te.join(2)
        res.err = (errbuf[0] if errbuf else b'').decode('utf-8', 'replace')
        res.elapsed = time.time() - t0
        self.runs.append(res)
        self.check(not res.timed_out, '%s: timeout after %ds' % (cmd, timeout))
        if SAN.search(res.text()) or (res.rc is not None and res.rc < 0):
            self.check(False, '%s: crash/sanitizer (rc=%s): %s' % (cmd, res.rc, res.err[:300].replace('\n', ' | ')))
        return res

    # ---- common outcomes
    def expect_ready(self, res, srv=None, dc=2, user=None):
        srv = srv or self.srv
        self.check(res.rc == 0, 'exit %s, expected 0' % res.rc)
        self.check(res.has(r'^STATE READY dc=%d\s*$' % dc), 'missing "STATE READY dc=%d" (state: %s)' % (dc, res.state()))
        u = res.user()
        if not self.check(u is not None, 'missing USER line'):
            return
        a = user or getattr(srv, 'std', None)
        if a:
            exp = (str(a.uid), a.first, a.last or '', a.username or '', a.phone)
            self.check(u == exp, 'USER %r, expected %r' % (u, exp))


# ------------------------------------------------------------------ helpers
def std_answers(a, phone=PHONE):
    d = {'phone': [phone], 'code': [a.code]}
    if a.password:
        d['password'] = [a.password]
    return d


def plain_login(t, **kw):
    srv = t.server(**kw)
    a = t.account(PHONE, home=2) if False else srv.std
    t.secrets += [('code', a.code)]
    res = t.run('login', std_answers(a))
    return srv, a, res


def err_code(res):
    m = res.grep(r'^ERR (-?\d+)')
    return int(m[-1].group(1)) if m else None


# ------------------------------------------------------------------ scenarios
@scenario('plain_login')
def sc_plain(t):
    srv, a, res = plain_login(t)
    t.expect_ready(res)
    t.check(res.has(r'^CODE type=0 len=5 timeout=60 next=1 hint=\s*$'), 'CODE line wrong: %s' % res.grep(r'^CODE'))
    t.check(res.prompts[:2] == ['phone', 'code'], 'prompt order %s' % res.prompts)
    t.check(len(srv.calls_of('auth.sendCode')) == 1 and len(srv.calls_of('auth.signIn')) == 1, 'call counts')
    t.check(srv.handshakes[2] == 1 and sum(srv.handshakes.values()) == 1, 'handshakes %s' % srv.handshakes)
    sc = srv.calls_of('auth.sendCode')[0][2]
    t.check(sc['settings']['_'] == 'codeSettings', 'settings')
    si = srv.calls_of('auth.signIn')[0][2]
    t.check(si['phone_code'] == a.code and si['phone_code_hash'] == list(srv.codes)[0], 'signIn params')
    # a second process: stored state, no new handshake, no login
    before = srv.handshakes[2]
    r2 = t.run('status')
    t.expect_ready(r2)
    t.check(srv.handshakes[2] == before, 'status did a new handshake')
    t.check(not r2.has(r'^PROMPT'), 'status prompted')
    t.check(len(srv.calls_of('auth.sendCode')) == 1, 'status sent a code')
    t.check(len(srv.calls_of('users.getUsers')) >= 1, 'status never asked users.getUsers')


@scenario('status_fresh_store')
def sc_status_fresh(t):
    srv = t.server()
    r = t.run('status')
    t.check(r.rc == 0 and r.has(r'^STATE PHONE\b'), 'status on empty store: rc=%s state=%s' % (r.rc, r.state()))


@scenario('phone_spaces_plus')
def sc_phone_fmt(t):
    srv = t.server()
    res = t.run('login', {'phone': ['+39 333 123 4567'], 'code': [srv.std.code]})
    t.secrets.append(('code', srv.std.code))
    t.expect_ready(res)
    n = [x for x in srv.notes if x.startswith('phone sent as')]
    if n:
        t.notes.append('wire phone format: ' + n[0])
    t.check(len(srv.calls_of('auth.sendCode')) == 1, 'sendCode count')


@scenario('phone_invalid_then_valid')
def sc_phone_invalid(t):
    srv = t.server()
    res = t.run('login', {'phone': ['12', PHONE], 'code': [srv.std.code]})
    t.secrets.append(('code', srv.std.code))
    t.check(res.has(r'^(RPCERR 400 PHONE_NUMBER_INVALID|ERR -?\d+)'), 'no error line for an invalid phone')
    t.expect_ready(res)
    t.check(res.prompts[:2] == ['phone', 'phone'], 'prompt not repeated: %s' % res.prompts)


@scenario('phone_invalid_five_errors')
def sc_five_errors(t):
    srv = t.server()
    srv.add_fault('auth.sendCode', ('rpc_error', 400, 'PHONE_NUMBER_INVALID'), times=100)
    res = t.run('login', lambda k, r: PHONE if k == 'phone' else None)
    t.check(res.rc == 1, 'exit %s, expected 1 after 5 consecutive errors' % res.rc)
    n = len(srv.calls_of('auth.sendCode'))
    t.check(n == 5, '%d sendCode calls before giving up, expected 5' % n)
    t.check(len(res.grep(r'^RPCERR 400 PHONE_NUMBER_INVALID')) == 5, 'RPCERR lines: %d' % len(res.grep(r'^RPCERR')))


@scenario('eof_at_prompt')
def sc_eof(t):
    srv = t.server()
    res = t.run('login', {})
    t.check(res.rc == 1 and res.prompts == ['phone'], 'rc=%s prompts=%s' % (res.rc, res.prompts))


@scenario('wrong_code_then_right')
def sc_wrong_code(t):
    srv = t.server()
    a = srv.std
    t.secrets.append(('code', a.code))
    bad = '00000' if a.code != '00000' else '11111'
    res = t.run('login', {'phone': [PHONE], 'code': [bad, a.code]})
    t.check(res.has(r'^RPCERR 400 PHONE_CODE_INVALID\s*$'), 'missing RPCERR 400 PHONE_CODE_INVALID')
    t.expect_ready(res)
    t.check(res.prompts == ['phone', 'code', 'code'], 'prompts %s' % res.prompts)
    t.check(len(srv.calls_of('auth.sendCode')) == 1 and len(srv.calls_of('auth.signIn')) == 2, 'call counts')


@scenario('expired_code_goes_back_to_phone')
def sc_expired(t):
    srv = t.server()
    a = srv.std
    t.secrets.append(('code', a.code))
    srv.add_fault('auth.signIn', ('rpc_error', 400, 'PHONE_CODE_EXPIRED'))
    res = t.run('login', {'phone': [PHONE, PHONE], 'code': [a.code, a.code]})
    t.check(res.has(r'^RPCERR 400 PHONE_CODE_EXPIRED\s*$'), 'missing RPCERR PHONE_CODE_EXPIRED')
    t.check(res.prompts[:3] == ['phone', 'code', 'phone'], 'after PHONE_CODE_EXPIRED expected the phone prompt: %s' % res.prompts)
    t.expect_ready(res)
    t.check(len(srv.calls_of('auth.sendCode')) == 2, 'sendCode count %d' % len(srv.calls_of('auth.sendCode')))


@scenario('migration_2_to_4_then_status')
def sc_mig(t):
    srv = t.server(accounts=False)
    a = t.account(PHONE, home=4)
    srv.std = a
    res = t.run('login', std_answers(a))
    t.expect_ready(res, dc=4)
    t.check([c[0] for c in srv.calls_of('auth.sendCode')] == [2, 4], 'sendCode DCs %s' % [c[0] for c in srv.calls_of('auth.sendCode')])
    t.check(all(c[0] == 4 for c in srv.calls_of('auth.signIn')), 'signIn not on DC 4')
    t.check(srv.handshakes[2] == 1 and srv.handshakes[4] == 1, 'handshakes %s' % srv.handshakes)
    c2, h4 = dict(srv.connections), srv.handshakes[4]
    r2 = t.run('status')
    t.expect_ready(r2, dc=4)
    t.check(srv.connections[2] == c2[2], 'status reconnected to DC 2')
    t.check(srv.handshakes == {**srv.handshakes, 4: h4} and srv.handshakes[4] == 1 and srv.handshakes[2] == 1,
            'status did a new handshake: %s' % srv.handshakes)
    t.check(srv.connections[4] == c2[4] + 1, 'status did not connect to DC 4')


@scenario('migration_loop_terminates')
def sc_loop(t):
    srv = t.server()
    srv.add_fault('auth.sendCode', ('rpc_error', 303, 'PHONE_MIGRATE_4'), dc=2, times=100)
    srv.add_fault('auth.sendCode', ('rpc_error', 303, 'PHONE_MIGRATE_2'), dc=4, times=100)
    res = t.run('login', {'phone': [PHONE]}, timeout=40)
    t.check(res.rc == 1, 'exit %s, expected 1' % res.rc)
    t.check(res.has(r'^(ERR|RPCERR) '), 'no error line')
    n = len(srv.calls_of('auth.sendCode'))
    t.check(n <= 5, '%d sendCode calls: the loop was not bounded' % n)
    t.check(sum(srv.handshakes.values()) <= 3, 'handshakes %s' % srv.handshakes)


@scenario('user_migrate_on_sign_in')
def sc_user_migrate(t):
    srv = t.server(accounts=False, sendcode_any_dc=True)
    a = t.account(PHONE, home=4)
    srv.std = a
    res = t.run('login', {'phone': [PHONE], 'code': [a.code, a.code]})
    t.check(len(srv.calls_of('auth.signIn', 2)) == 1, 'signIn on DC 2 count')
    t.check(res.has(r'^STATE READY dc=4'), 'no READY on DC 4 (state=%s prompts=%s lines=%s)' % (
        res.state(), res.prompts, [l for l in res.lines if l.startswith(('RPCERR', 'ERR'))]))
    if res.prompts.count('code') > 1 and res.has(r'^STATE READY dc=4'):
        t.notes.append('USER_MIGRATE: the code had to be typed twice (not transparent)')
    t.check(res.rc == 0, 'exit %s' % res.rc)


@scenario('twofa_right')
def sc_2fa(t):
    srv = t.server(accounts=False)
    a = t.account(PHONE, home=2, password='correct horse battery', hint='first pet')
    srv.std = a
    res = t.run('login', std_answers(a))
    t.expect_ready(res)
    t.check(res.has(r'^PWHINT first pet\s*$'), 'PWHINT missing: %s' % res.grep(r'PWHINT'))
    t.check(res.prompts == ['phone', 'code', 'password'], 'prompts %s' % res.prompts)
    ngp, ncp = len(srv.calls_of('account.getPassword')), len(srv.calls_of('auth.checkPassword'))
    t.check(ncp == 1 and ngp in (1, 2), 'call counts getPassword=%d checkPassword=%d' % (ngp, ncp))
    t.check(getattr(srv, 'srp_failures', 0) == 0, 'SRP check failed on the server')


@scenario('twofa_wrong_then_right')
def sc_2fa_wrong(t):
    srv = t.server(accounts=False)
    a = t.account(PHONE, home=2, password='s3cret!', hint='h')
    srv.std = a
    t.secrets.append(('wrong password', 'wrong-pw-xyz'))
    d = std_answers(a)
    d['password'] = ['wrong-pw-xyz', a.password]
    res = t.run('login', d)
    t.check(res.has(r'^RPCERR 400 PASSWORD_HASH_INVALID\s*$'), 'missing RPCERR PASSWORD_HASH_INVALID')
    t.expect_ready(res)
    t.check(res.prompts.count('password') == 2, 'prompts %s' % res.prompts)
    ngp, ncp = len(srv.calls_of('account.getPassword')), len(srv.calls_of('auth.checkPassword'))
    t.check(ncp == 2 and ngp >= 2, 'fresh SRP parameters not fetched on every attempt (getPassword=%d checkPassword=%d)' % (ngp, ncp))
    t.check(srv.srp_failures == 1, 'srp failures %s' % getattr(srv, 'srp_failures', None))


@scenario('twofa_non_ascii_password')
def sc_2fa_utf8(t):
    srv = t.server(accounts=False)
    a = t.account(PHONE, home=2, password='Pässwörd-日本語-\U0001F511', hint='è 日')
    srv.std = a
    res = t.run('login', std_answers(a))
    t.expect_ready(res)
    t.check(res.has('^PWHINT è 日\\s*$'), 'PWHINT not UTF-8 intact: %s' % res.grep('PWHINT'))
    t.check(getattr(srv, 'srp_failures', 0) == 0, 'SRP mismatch with a UTF-8 password')


@scenario('twofa_srp_id_invalid_once')
def sc_srp_id(t):
    srv = t.server(accounts=False)
    a = t.account(PHONE, home=2, password='pw-srp', hint='h')
    srv.std = a
    srv.add_fault('auth.checkPassword', ('rpc_error', 400, 'SRP_ID_INVALID'))
    d = std_answers(a)
    d['password'] = [a.password, a.password]
    res = t.run('login', d)
    t.expect_ready(res)
    t.check(len(srv.calls_of('account.getPassword')) >= 2, 'no fresh getPassword after SRP_ID_INVALID')
    t.check(res.has(r'^RPCERR 400 SRP_ID_INVALID') or len(res.prompts) == 3, 'SRP_ID_INVALID neither reported nor retried')


_UNSAFE = []


def unsafe_prime():
    if not _UNSAFE:
        _UNSAFE.append(ms.gen_unsafe_prime())
    return _UNSAFE[0]


def composite_near(p):
    c = p - 2
    while ms.is_prime(c):
        c -= 2
    return c


def evil_variants():
    P = ls.TG_PRIME
    return {
        'p_composite': lambda r: r['current_algo'].update(p=composite_near(P).to_bytes(256, 'big')),
        'p_unsafe_prime': lambda r: r['current_algo'].update(p=unsafe_prime().to_bytes(256, 'big')),
        'p_255_bytes': lambda r: r['current_algo'].update(p=(P >> 8).to_bytes(255, 'big')),
        'g_1': lambda r: r['current_algo'].update(g=1),
        'g_not_generator_2': lambda r: r['current_algo'].update(g=2),
        'g_8': lambda r: r['current_algo'].update(g=8),
        'B_zero': lambda r: r.update(srp_B=bytes(256)),
        'B_equal_p': lambda r: r.update(srp_B=ls.P_BYTES),
        'B_above_p': lambda r: r.update(srp_B=b'\xff' * 256),
        'algo_unknown': lambda r: r.update(current_algo={'_': 'passwordKdfAlgoUnknown'}),
    }


def make_evil(name, mut):
    @scenario('srp_malicious_' + name)
    def f(t):
        srv = t.server(accounts=False)
        a = t.account(PHONE, home=2, password='pw-evil-1', hint='h')
        srv.std = a

        def ov(res, acct):
            mut(res)
            return res
        srv.srp_override = ov
        res = t.run('login', std_answers(a))
        t.check(len(srv.calls_of('auth.checkPassword')) == 0, 'client sent auth.checkPassword (A/M1) with %s parameters' % name)
        t.check(not res.has(r'^STATE READY'), 'client became READY')
        t.check(res.rc == 1, 'exit %s, expected 1' % res.rc)
        t.check(res.has(r'^(ERR|RPCERR) '), 'no error reported')
        e = err_code(res)
        if name == 'algo_unknown':
            t.check(e == -23, 'ERR %s, expected -23 (unsupported)' % e)
    return f


for _n, _m in evil_variants().items():
    make_evil(_n, _m)


@scenario('resend')
def sc_resend(t):
    srv = t.server()
    a = srv.std
    t.secrets.append(('code', a.code))
    res = t.run('login', {'phone': [PHONE], 'code': ['!resend', a.code]})
    t.expect_ready(res)
    t.check(len(res.grep(r'^CODE ')) == 2, 'CODE lines: %s' % res.grep(r'^CODE'))
    t.check(res.has(r'^CODE type=1 len=5 timeout=0 next=0 hint=\s*$'), 'second CODE line: %s' % [m.group(0) for m in res.grep(r'^CODE')])
    rc = srv.calls_of('auth.resendCode')
    t.check(len(rc) == 1, 'resendCode count %d' % len(rc))
    if rc:
        t.check(rc[0][2]['phone_code_hash'] == list(srv.codes)[0] and ls.re.sub(r'\D', '', rc[0][2]['phone_number']) == PHONE,
                'resendCode params %r' % (rc[0][2],))
    t.check(len(srv.calls_of('auth.sendCode')) == 1, 'sendCode repeated')


@scenario('resend_new_hash')
def sc_resend_hash(t):
    srv = t.server(resend_new_hash=True)
    a = srv.std
    t.secrets.append(('code', a.code))
    res = t.run('login', {'phone': [PHONE], 'code': ['!resend', a.code]})
    t.expect_ready(res)
    h = list(srv.codes)
    t.check(srv.calls_of('auth.signIn')[0][2]['phone_code_hash'] == h[-1], 'signIn did not use the hash of the resend')


@scenario('resend_unavailable')
def sc_resend_unav(t):
    srv = t.server()
    a = srv.std
    t.secrets.append(('code', a.code))
    srv.code_type_fn = lambda s, ac, n: ls.default_code_type(s, ac, 0) if n == 0 else None
    res = t.run('login', {'phone': [PHONE], 'code': ['!resend', a.code]})
    t.check(res.has(r'^RPCERR 400 SEND_CODE_UNAVAILABLE'), 'missing RPCERR SEND_CODE_UNAVAILABLE')
    t.expect_ready(res)
    t.check(res.prompts[:3] == ['phone', 'code', 'code'], 'prompts %s' % res.prompts)


@scenario('cancel')
def sc_cancel(t):
    srv = t.server()
    a = srv.std
    t.secrets.append(('code', a.code))
    res = t.run('login', {'phone': [PHONE, PHONE], 'code': ['!cancel', a.code]})
    cc = srv.calls_of('auth.cancelCode')
    t.check(len(cc) == 1, 'cancelCode count %d' % len(cc))
    if cc:
        t.check(cc[0][2]['phone_code_hash'] == list(srv.codes)[0], 'cancelCode hash')
    t.check(res.prompts[:3] == ['phone', 'code', 'phone'], 'prompts %s' % res.prompts)
    t.expect_ready(res)
    t.check(len(srv.calls_of('auth.sendCode')) == 2, 'sendCode count')


@scenario('cancel_server_error')
def sc_cancel_err(t):
    srv = t.server()
    a = srv.std
    t.secrets.append(('code', a.code))
    srv.add_fault('auth.cancelCode', ('rpc_error', 400, 'PHONE_CODE_EXPIRED'))
    res = t.run('login', {'phone': [PHONE, PHONE], 'code': ['!cancel', a.code]})
    t.check(res.prompts[:3] == ['phone', 'code', 'phone'], 'cancel is best effort, must go back to PHONE: %s' % res.prompts)
    t.expect_ready(res)


def code_type_cases():
    S = lambda n: {'_': 'auth.codeType' + n}
    T_ = lambda n, **kw: dict({'_': 'auth.sentCodeType' + n}, **kw)
    return [
        ('app', T_('App', length=6), S('Sms'), 30, r'^CODE type=0 len=6 timeout=30 next=1 hint=\s*$', None),
        ('sms', T_('Sms', length=5), S('Call'), 120, r'^CODE type=1 len=5 timeout=120 next=1 hint=\s*$', None),
        ('call', T_('Call', length=4), S('FlashCall'), None, r'^CODE type=2 len=4 timeout=0 next=1 hint=\s*$', None),
        ('flashcall', T_('FlashCall', pattern='+39333*'), S('MissedCall'), 60, r'^CODE type=3 len=\d+ timeout=60 next=1 hint=\+39333\*\s*$', None),
        ('missedcall', T_('MissedCall', prefix='+39333', length=6), S('FragmentSms'), None,
         r'^CODE type=4 len=6 timeout=0 next=1 hint=\+39333\s*$', None),
        ('email', T_('EmailCode', apple_signin_allowed=True, google_signin_allowed=True, email_pattern='a***@g***.com', length=6,
                     reset_available_period=86400, reset_pending_date=1900000000), None, 60,
         r'^CODE type=5 len=6 timeout=60 next=0 hint=a\*\*\*@g\*\*\*\.com\s*$', None),
        ('fragment', T_('FragmentSms', url='https://fragment.example.invalid/login', length=5), None, None,
         r'^CODE type=6 len=5 timeout=0 next=0 hint=https://fragment\.example\.invalid/login\s*$', None),
        ('smsword', T_('SmsWord', beginning='ap'), None, 45, r'^CODE type=7 len=\d+ timeout=45 next=0 hint=ap\s*$', 'apple'),
        ('smsphrase', T_('SmsPhrase', beginning='blue'), None, None, r'^CODE type=7 len=\d+ timeout=0 next=0 hint=blue\s*$', 'blue sky day'),
        ('smsword_nobeginning', T_('SmsWord'), None, None, r'^CODE type=7 len=\d+ timeout=0 next=0 hint=\s*$', 'zebra'),
        ('firebase', T_('FirebaseSms', nonce=b'n' * 16, receipt='r', push_timeout=30, length=6), None, None,
         r'^CODE type=1 len=6 ', None),
        ('firebase_integrity', T_('FirebaseSms', play_integrity_project_id=1234, play_integrity_nonce=b'x' * 16, length=6), None, None,
         r'^CODE type=1 len=6 ', None),
        ('setup_email_required', T_('SetUpEmailRequired', apple_signin_allowed=True), None, None, 'UNSUPPORTED', None),
        ('payment_required', {'_': 'auth.sentCodePaymentRequired', 'store_product': 'p', 'phone_code_hash': 'abcdef0123',
                              'support_email_address': 'a@b.c', 'support_email_subject': 's', 'premium_days': 7,
                              'currency': 'EUR', 'amount': 499}, None, None, 'UNSUPPORTED', None),
        ('success', 'SUCCESS', None, None, 'SUCCESS', None),
    ]


def make_codetype(name, typ, nxt, timeout, rx, code):
    @scenario('code_type_' + name)
    def f(t):
        srv = t.server()
        a = srv.std
        if code:
            a.code = code
        t.secrets.append(('code', a.code))
        ty = typ
        if typ == 'SUCCESS':
            ty = {'_': 'auth.sentCodeSuccess', 'authorization': srv.authorization(a)}
        srv.code_type_fn = lambda s, ac, n: (ty, nxt, timeout)
        res = t.run('login', {'phone': [PHONE], 'code': [a.code]})
        if rx == 'UNSUPPORTED':
            t.check(res.rc == 1 and not res.has(r'^STATE READY'), 'rc=%s state=%s' % (res.rc, res.state()))
            t.check(err_code(res) == -23, 'ERR %s, expected -23 (TGL_ERR_UNSUPPORTED)' % err_code(res))
            t.check(not srv.calls_of('auth.signIn'), 'signIn was sent for an unsupported flow')
        elif rx == 'SUCCESS':
            t.expect_ready(res)
            t.check('code' not in res.prompts, 'asked for a code after sentCodeSuccess')
            t.check(not srv.calls_of('auth.signIn'), 'signIn sent after sentCodeSuccess')
        elif name.startswith('firebase'):
            if res.has(r'^ERR -23'):
                t.notes.append('firebase sms: reported as unsupported (-23)')
            else:
                t.check(res.has(rx), 'CODE line: %s' % [m.group(0) for m in res.grep(r'^CODE')])
                t.expect_ready(res)
        else:
            t.check(res.has(rx), 'CODE line %s does not match %s' % ([m.group(0) for m in res.grep(r'^CODE')], rx))
            t.expect_ready(res)
            si = srv.calls_of('auth.signIn')
            if name == 'email' and si:
                q = si[0][2]
                t.check(q.get('email_verification', {}).get('code') == a.code and 'phone_code' not in q,
                        'email code type: signIn must carry email_verification only: %r' % q)
    return f


for _c in code_type_cases():
    make_codetype(*_c)


@scenario('signup')
def sc_signup(t):
    srv = t.server(accounts=False)
    a = t.account('393335550001', home=2, registered=False, first='', last='', username=None)
    first, last = 'Zoë', 'Müller-日本'
    res = t.run('login', {'phone': [a.phone], 'code': [a.code], 'signup_first': [first], 'signup_last': [last]})
    t.check(res.has(r'^STATE SIGNUP\b'), 'no STATE SIGNUP')
    t.check(res.prompts == ['phone', 'code', 'signup_first', 'signup_last'], 'prompts %s' % res.prompts)
    t.check(getattr(srv, 'signups', None) == [(first, last)], 'signUp names on the wire: %r' % getattr(srv, 'signups', None))
    t.check(res.rc == 0 and res.has(r'^STATE READY'), 'rc=%s' % res.rc)
    u = res.user()
    t.check(u is not None and u[1] == first and u[2] == last, 'USER %r' % (u,))
    t.check(not srv.calls_of('auth.signIn')[1:], 'signIn repeated')


@scenario('flood_wait_not_slept')
def sc_flood(t):
    srv = t.server()
    srv.add_fault('auth.sendCode', ('rpc_error', 420, 'FLOOD_WAIT_3600'))
    res = t.run('login', {'phone': [PHONE]}, timeout=30)
    t.check(res.has(r'^RPCERR 420 FLOOD_WAIT_3600\s*$'), 'missing RPCERR 420 FLOOD_WAIT_3600')
    t.check(res.elapsed < 15, 'took %.1fs: the client slept' % res.elapsed)
    t.check(res.rc == 1, 'rc %s' % res.rc)
    t.check(res.prompts == ['phone', 'phone'], 'prompt not repeated: %s' % res.prompts)


@scenario('flood_wait_on_sign_in')
def sc_flood2(t):
    srv = t.server()
    a = srv.std
    t.secrets.append(('code', a.code))
    srv.add_fault('auth.signIn', ('rpc_error', 420, 'FLOOD_WAIT_86400'))
    res = t.run('login', {'phone': [PHONE], 'code': [a.code, a.code]}, timeout=30)
    t.check(res.has(r'^RPCERR 420 FLOOD_WAIT_86400'), 'missing RPCERR')
    t.check(res.elapsed < 15, 'client slept')
    t.expect_ready(res)


@scenario('api_id_invalid')
def sc_api_id(t):
    srv = t.server(api_id_invalid=True)
    res = t.run('login', {'phone': [PHONE]})
    t.check(res.has(r'^RPCERR 400 API_ID_INVALID\s*$'), 'missing RPCERR 400 API_ID_INVALID')
    t.check(res.rc == 1, 'rc %s' % res.rc)


@scenario('logout_then_status')
def sc_logout(t):
    srv, a, res = plain_login(t)
    t.expect_ready(res)
    k = srv.key_ids(2)
    r2 = t.run('logout')
    t.check(r2.rc == 0 and r2.has(r'^LOGGED_OUT\s*$'), 'logout rc=%s %s' % (r2.rc, r2.lines))
    t.check(getattr(srv, 'logged_out', 0) == 1, 'auth.logOut not sent')
    r3 = t.run('status')
    t.check(r3.rc == 0 and r3.has(r'^STATE PHONE\b'), 'status after logout: rc=%s state=%s' % (r3.rc, r3.state()))
    t.check(not r3.has(r'^USER '), 'USER printed after logout')
    # a login must work again
    r4 = t.run('login', std_answers(a))
    t.expect_ready(r4)


@scenario('logout_server_error_keeps_state')
def sc_logout_err(t):
    srv, a, res = plain_login(t)
    t.expect_ready(res)
    srv.add_fault('auth.logOut', ('rpc_error', 500, 'INTERNAL'))
    r2 = t.run('logout')
    t.check(r2.rc != 0 and not r2.has(r'^LOGGED_OUT'), 'logout reported success on a server error (rc=%s)' % r2.rc)
    r3 = t.run('status')
    t.expect_ready(r3)


@scenario('logout_connection_dropped_keeps_state')
def sc_logout_drop(t):
    srv, a, res = plain_login(t)
    srv.add_fault('auth.logOut', ('drop',))
    r2 = t.run('logout')
    t.check(r2.rc != 0 and not r2.has(r'^LOGGED_OUT'), 'logout reported success without an answer (rc=%s)' % r2.rc)
    t.check(len(srv.calls_of('auth.logOut')) == 1, 'logOut repeated silently (%d)' % len(srv.calls_of('auth.logOut')))
    r3 = t.run('status')
    t.expect_ready(r3)


@scenario('logout_already_revoked')
def sc_logout_revoked(t):
    srv, a, res = plain_login(t)
    srv.revoke(2, 'AUTH_KEY_UNREGISTERED')
    r2 = t.run('logout')
    t.check(r2.rc == 0 and r2.has(r'^LOGGED_OUT'), 'logout on an invalid session: rc=%s %s' % (r2.rc, r2.lines))
    r3 = t.run('status')
    t.check(r3.rc == 0 and r3.has(r'^STATE PHONE'), 'status: rc=%s state=%s' % (r3.rc, r3.state()))


@scenario('reset')
def sc_reset(t):
    srv, a, res = plain_login(t)
    t.expect_ready(res)
    conns = dict(srv.connections)
    r2 = t.run('reset')
    t.check(r2.rc == 0 and r2.has(r'^RESET\s*$'), 'reset rc=%s %s' % (r2.rc, r2.lines))
    t.check(srv.connections == conns and not getattr(srv, 'logged_out', 0), 'reset contacted the server')
    t.check(not t.snap(), 'store not empty after reset: %s' % list(t.snap()))
    r3 = t.run('status')
    t.check(r3.rc == 0 and r3.has(r'^STATE PHONE'), 'status after reset: %s' % r3.state())
    t.check(srv.handshakes[2] == 2, 'no new handshake after reset')


@scenario('key_404_while_logged_in')
def sc_404_in(t):
    srv, a, res = plain_login(t)
    t.expect_ready(res)
    snap, kids, hs = t.snap(), srv.key_ids(2), srv.handshakes[2]
    srv.add_fault('*', ('transport', -404), dc=2, times=100, stage='packet')
    r2 = t.run('status')
    t.check(r2.rc == 3 and err_code(r2) == -21, 'rc=%s ERR=%s, expected rc 3, ERR -21' % (r2.rc, err_code(r2)))
    t.check(t.snap() == snap, 'stored files changed after a (forgeable) -404')
    t.check(srv.handshakes[2] == hs, 'new handshake after -404 while logged in')
    srv.faults.clear()
    r3 = t.run('status')
    t.expect_ready(r3)
    t.check(srv.key_ids(2) == kids and srv.handshakes[2] == hs, 'status after the -404 did not reuse the same key')
    t.check(t.snap() == snap, 'stored files changed')


@scenario('key_404_while_logged_out_forgotten_key')
def sc_404_out(t):
    srv = t.server()
    r1 = t.run('status')
    t.check(r1.rc == 0 and r1.has(r'^STATE PHONE'), 'status 1: %s' % r1.state())
    k1 = srv.key_ids(2)
    t.check(len(k1) == 1, 'no key created')
    srv.forget_keys(2)
    r2 = t.run('status')
    t.check(r2.rc == 0 and r2.has(r'^STATE PHONE'), 'status 2 rc=%s %s' % (r2.rc, r2.lines))
    t.check(srv.handshakes[2] == 2 and srv.key_ids(2) and srv.key_ids(2) != k1, 'no new handshake after -404')
    r3 = t.run('status')
    t.check(r3.rc == 0 and srv.handshakes[2] == 2, 'new key not stored')


@scenario('key_404_while_logged_out_transport_fault')
def sc_404_out2(t):
    srv = t.server()
    t.run('status')
    t.check(srv.wait_quiet(), 'connections of the first run still open')
    srv.add_fault('*', ('transport', -404), dc=2, times=1, stage='packet')
    r2 = t.run('status')
    t.check(r2.rc == 0 and r2.has(r'^STATE PHONE'), 'rc=%s %s' % (r2.rc, r2.lines))
    t.check(srv.handshakes[2] == 2, 'handshakes %d, expected 2' % srv.handshakes[2])
    # also during the login flow
    r3 = t.run('login', std_answers(srv.std))
    t.secrets.append(('code', srv.std.code))
    t.expect_ready(r3)


@scenario('key_404_while_logged_out_in_login')
def sc_404_login(t):
    srv = t.server()
    t.run('status')
    srv.forget_keys(2)
    r = t.run('login', std_answers(srv.std))
    t.secrets.append(('code', srv.std.code))
    t.expect_ready(r)
    t.check(srv.handshakes[2] == 2, 'handshakes %s' % srv.handshakes)


def make_revoked(txt):
    @scenario('revoked_' + txt.lower())
    def f(t):
        srv, a, res = plain_login(t)
        t.expect_ready(res)
        srv.revoke(2, txt)
        r2 = t.run('status')
        t.check(r2.rc == 4 and err_code(r2) == -22, 'rc=%s ERR=%s, expected rc 4, ERR -22' % (r2.rc, err_code(r2)))
        t.check(not r2.has(r'^USER '), 'USER printed for a revoked session')
        r3 = t.run('status')
        t.check(r3.rc == 0 and r3.has(r'^STATE PHONE\b'), 'state not cleared: rc=%s %s' % (r3.rc, r3.state()))
        # a fresh login must work
        srv.keys.clear()
        r4 = t.run('login', std_answers(a))
        t.expect_ready(r4)
    return f


for _t in ('AUTH_KEY_UNREGISTERED', 'SESSION_REVOKED', 'SESSION_EXPIRED', 'USER_DEACTIVATED'):
    make_revoked(_t)


@scenario('drop_after_sign_in_not_repeated')
def sc_drop_signin(t):
    srv = t.server()
    a = srv.std
    t.secrets.append(('code', a.code))
    srv.add_fault('auth.signIn', ('drop',))
    state = {'sent': 0}

    def ans(kind, res):
        if kind == 'phone':
            return PHONE
        n = len(srv.calls_of('auth.signIn'))
        if state['sent']:
            t.check(n == 1, 'signIn count %d when the user is asked again: the request was repeated silently' % n)
        state['sent'] += 1
        return a.code if state['sent'] <= 2 else None
    res = t.run('login', ans)
    t.check(state['sent'] == 2, 'the user was asked %d times for the code' % state['sent'])
    t.check(res.has(r'^ERR -?\d+'), 'dropped connection not reported as ERR')
    t.expect_ready(res)
    t.check(len(srv.calls_of('auth.signIn')) == 2, 'signIn count %d' % len(srv.calls_of('auth.signIn')))


@scenario('drop_after_send_code_not_repeated')
def sc_drop_send(t):
    srv = t.server()
    srv.add_fault('auth.sendCode', ('drop',))
    seen = {'n': 0}

    def ans(kind, res):
        if kind == 'phone':
            seen['n'] += 1
            if seen['n'] == 2:
                t.check(len(srv.calls_of('auth.sendCode')) == 1, 'sendCode repeated silently')
            return PHONE if seen['n'] <= 2 else None
        return srv.std.code
    t.secrets.append(('code', srv.std.code))
    res = t.run('login', ans)
    t.check(seen['n'] == 2, 'phone asked %d times' % seen['n'])
    t.expect_ready(res)


@scenario('drop_before_any_request_reconnects')
def sc_drop_idle(t):
    srv = t.server()
    r0 = t.run('status')
    t.check(r0.rc == 0, 'status rc %s' % r0.rc)
    srv.drop_after_init = 1
    t.secrets.append(('code', srv.std.code))
    res = t.run('login', std_answers(srv.std), delay=0.4)
    t.check(srv.drop_after_init == 0, 'the server never dropped the idle connection')
    t.expect_ready(res)
    t.check(len(srv.calls_of('auth.sendCode')) == 1, 'sendCode count %d' % len(srv.calls_of('auth.sendCode')))
    t.check(res.prompts == ['phone', 'code'], 'prompts %s (an error was reported instead of reconnecting)' % res.prompts)


def make_wrap(name, wrap):
    @scenario('transport_' + name)
    def f(t):
        srv = t.server(wrap=set(wrap))
        res = t.run('login', std_answers(srv.std))
        t.secrets.append(('code', srv.std.code))
        t.expect_ready(res)
        r2 = t.run('status')
        t.expect_ready(r2)
        t.check(all(c[0] == 2 for c in srv.calls), 'calls on other DCs: %s' % {c[0] for c in srv.calls})
        t.check(srv.connections[1] + sum(srv.connections[d] for d in (3, 4, 5)) == 0,
                'an update with bogus dc_options redirected the client: %s' % srv.connections)
    return f


for _n, _w in [('updates', ('noise',)), ('gzip_inner', ('gzip',)), ('gzip_outer', ('gzip_outer',)),
               ('container', ('container',)), ('everything', ('noise', 'container', 'gzip'))]:
    make_wrap(_n, _w)


@scenario('transport_everything_twofa_signup')
def sc_wrap_2fa(t):
    srv = t.server(accounts=False, wrap={'noise', 'container', 'gzip'})
    a = t.account(PHONE, home=2, password='pw-wrap', hint='h')
    srv.std = a
    res = t.run('login', std_answers(a))
    t.expect_ready(res)


def _cfg():
    s = ls.LoginServer(None, 0, '')
    s.base = 1000
    return s.config(2)


def malformed_cases():
    sch = ls.SCHEMA

    def sc_ok(h=b'abcd0123456789ab'):
        return sch.enc_result('auth.SentCode', {'_': 'auth.sentCode', 'type': {'_': 'auth.sentCodeTypeApp', 'length': 5},
                                                'phone_code_hash': 'x'})
    big = ls.zlib.compress(b'\0' * (96 << 20), 1)
    return [
        ('truncated', 'auth.sendCode', lambda d: d[:-4]),
        ('truncated_to_ctor', 'auth.sendCode', lambda d: d[:4]),
        ('empty', 'auth.sendCode', lambda d: b''),
        ('trailing_bytes', 'auth.sendCode', lambda d: d + b'\x01\x02\x03\x04'),
        ('unknown_constructor', 'auth.sendCode', lambda d: b'\xde\xad\xbe\xef' + d[4:]),
        ('wrong_type', 'auth.sendCode', lambda d: sch.enc_result('Config', _cfg())),
        ('string_len_overflow', 'auth.sendCode', lambda d: ls.p32(0x5e002502) + ls.p32(0) + ls.p32(0x3dbb5986) + ls.p32(5) +
                                                          b'\xfe\xff\xff\xff' + b'abcd'),
        ('bad_flag_bits', 'auth.sendCode', lambda d: ls.p32(0x5e002502) + ls.p32(0x80000000) + d[8:]),
        ('nested_type_mismatch', 'auth.sendCode', lambda d: ls.p32(0x5e002502) + ls.p32(0) + ls.p32(0xcc1a241e) + d[12:]),
        ('gzip_garbage', 'auth.sendCode', lambda d: ls.p32(ls.C_GZIP) + ls.tl_bytes(b'not gzip at all' * 3)),
        ('gzip_bomb', 'auth.sendCode', lambda d: ls.p32(ls.C_GZIP) + ls.tl_bytes(
            (lambda c: c.compress(b'\0' * (96 << 20)) + c.flush())(ls.zlib.compressobj(1, ls.zlib.DEFLATED, 31)))),
        ('gzip_truncated', 'auth.sendCode', lambda d: ls.p32(ls.C_GZIP) + ls.tl_bytes(ls.gz(d)[:-6])),
        ('rpc_error_non_utf8', 'auth.sendCode', lambda d: ls.p32(ls.C_RPC_ERROR) + ls.pi32(400) + ls.tl_bytes(b'\xff\xfe\x00BAD')),
        ('rpc_error_huge_text', 'auth.sendCode', lambda d: ls.p32(ls.C_RPC_ERROR) + ls.pi32(400) + ls.tl_bytes(b'X' * 70000)),
        ('rpc_error_truncated', 'auth.sendCode', lambda d: ls.p32(ls.C_RPC_ERROR) + ls.pi32(400)),
    ]


def make_malformed(name, method, fn):
    @scenario('malformed_' + name)
    def f(t):
        srv = t.server()
        srv.add_fault(method, ('raw', fn))
        res = t.run('login', {'phone': [PHONE]}, timeout=60)
        t.check(res.rc == 1, 'exit %s, expected 1' % res.rc)
        t.check(res.has(r'^(ERR|RPCERR) '), 'no error line')
        t.check(not res.has(r'^(STATE CODE|STATE READY)'), 'accepted a malformed answer: %s' % res.state())
        t.check(not res.has(r'^PROMPT code'), 'went on to the code prompt after a malformed answer')
        # the client must still work afterwards
        t.secrets.append(('code', srv.std.code))
        r2 = t.run('login', std_answers(srv.std))
        t.expect_ready(r2)
    return f


for _n, _m, _f in malformed_cases():
    make_malformed(_n, _m, _f)


@scenario('malformed_get_users_vector_overflow')
def sc_malformed_users(t):
    srv, a, res = plain_login(t)
    t.expect_ready(res)
    snap = t.snap()
    srv.add_fault('users.getUsers', ('raw', lambda d: ls.p32(ls.C_VECTOR) + ls.p32(0x7fffffff)))
    r2 = t.run('status')
    t.check(r2.rc != 0 and r2.has(r'^ERR -?\d+') and not r2.has(r'^USER '), 'rc=%s lines=%s' % (r2.rc, r2.lines))
    t.check(t.snap() == snap, 'store changed')
    r3 = t.run('status')
    t.expect_ready(r3)


@scenario('malformed_user_string_not_utf8')
def sc_bad_utf8(t):
    srv, a, res = plain_login(t)
    d = {'x': None}

    def raw(default):
        # a user whose first_name has invalid UTF-8: patch the encoded bytes
        return default.replace(b'Mario', b'Ma\xff\xfe\xc3')
    srv.add_fault('users.getUsers', ('raw', raw))
    r2 = t.run('status')
    t.check(not SAN.search(r2.text()), 'crash')
    t.check(r2.rc in (0, 1, 2), 'rc %s' % r2.rc)
    u = r2.user()
    if r2.rc == 0 and u:
        t.notes.append('invalid UTF-8 in first_name passed through to USER: %r' % (u[1],))


@scenario('corrupted_auth_file')
def sc_corrupt(t):
    srv, a, res = plain_login(t)
    t.expect_ready(res)
    files = t.files('auth.dc2')
    if not t.check(files, 'no auth.dc2* file in the store: %s' % list(t.snap())):
        return
    path = files[0]
    orig = open(path, 'rb').read()
    hs = srv.handshakes[2]
    kinds = {
        'flip_middle': lambda b: b[:len(b) // 2] + bytes([b[len(b) // 2] ^ 0x5a]) + b[len(b) // 2 + 1:],
        'flip_key_tail': lambda b: b[:270] + bytes([b[270] ^ 1]) + b[271:],
        'flip_magic': lambda b: bytes([b[0] ^ 1]) + b[1:],
        'truncated': lambda b: b[:len(b) // 2],
        'empty': lambda b: b'',
        'garbage': lambda b: os.urandom(len(b)),
        'garbage_short': lambda b: os.urandom(7),
    }
    for kn, fn in kinds.items():
        bad = fn(orig)
        with open(path, 'wb') as f:
            f.write(bad)
        snap = t.snap()
        r2 = t.run('status')
        t.check(r2.rc not in (0, None), '[%s] status succeeded (rc 0) on a corrupted key file' % kn)
        t.check(not r2.has(r'^USER'), '[%s] USER printed' % kn)
        t.check(open(path, 'rb').read() == bad, '[%s] corrupted file overwritten' % kn)
        t.check(t.snap() == snap, '[%s] store changed' % kn)
        t.check(srv.handshakes[2] == hs, '[%s] new handshake after a corrupted key (failure treated as absent)' % kn)
        r3 = t.run('login', {'phone': [PHONE]})
        t.check(r3.rc != 0 and not r3.has(r'^STATE READY') and open(path, 'rb').read() == bad,
                '[%s] login on corrupted key: rc=%s' % (kn, r3.rc))
        t.check(srv.handshakes[2] == hs, '[%s] login did a handshake over a corrupted key' % kn)
    with open(path, 'wb') as f:
        f.write(orig)
    r4 = t.run('status')
    t.expect_ready(r4)


@scenario('corrupted_state_file')
def sc_corrupt_state(t):
    srv, a, res = plain_login(t)
    files = [f for f in t.files('state')]
    if not t.check(files, 'no state* file in the store: %s' % list(t.snap())):
        return
    orig = open(files[0], 'rb').read()
    bad = orig[:len(orig) // 2] + bytes([orig[len(orig) // 2] ^ 0xff]) + orig[len(orig) // 2 + 1:]
    with open(files[0], 'wb') as f:
        f.write(bad)
    r2 = t.run('status')
    t.check(not r2.has(r'^STATE READY dc=2'), 'a corrupted state file was accepted as READY')
    t.check(open(files[0], 'rb').read() == bad, 'corrupted state file overwritten')


# ------------------------------------------------------------------ global checks and runner
def secret_scan(t):
    texts = '\n'.join(r.text() for r in t.runs)
    if not t.runs:
        return
    probes = list(t.secrets)
    for s in t.srvs:
        for k in s.all_keys:
            probes.append(('auth key hex', k.hex()))
            probes.append(('auth key hex (upper)', k.hex().upper()))
            probes.append(('auth key base64', base64.b64encode(k).decode()))
            probes.append(('auth key half', k.hex()[:32]))
            probes.append(('auth key tail', k.hex()[-32:]))
    for what, val in probes:
        if val and val in texts:
            t.errs.append('SECRET LEAK in stdout/stderr: %s' % what)
    # store must not hold the code or the password in clear
    for what, val in t.secrets:
        if what in ('code', 'password', 'wrong password') and val:
            for d, _, fs in os.walk(t.store):
                for f in fs:
                    with open(os.path.join(d, f), 'rb') as fh:
                        if val.encode('utf-8') in fh.read():
                            t.errs.append('SECRET in store file %s: %s' % (f, what))


def run_scenario(name, fn, fx, cli, keep):
    t = T(name, fx, cli)
    t0 = time.time()
    try:
        fn(t)
        secret_scan(t)
        for s in t.srvs:
            for v in s.violations:
                t.errs.append('SERVER saw a protocol violation: ' + v[:400])
    except Exception as e:
        import traceback
        t.errs.append('test error: %r %s' % (e, traceback.format_exc()[-600:]))
    finally:
        if not keep:
            t.close()
    return t, time.time() - t0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('-v', action='store_true')
    ap.add_argument('-k', default='')
    ap.add_argument('-j', type=int, default=4)
    ap.add_argument('--cli', default=os.path.join(ROOT, 'build', 'tgl_login'))
    ap.add_argument('--keep', action='store_true')
    a = ap.parse_args()
    if not os.access(a.cli, os.X_OK):
        print('ERROR: %s missing or not executable (make build/tgl_login)' % a.cli)
        return 1
    tmp = tempfile.mkdtemp(prefix='tgl_login_fx_')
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
                    print('FAIL %-44s %.1fs' % (n, dt))
                    for e in t.errs:
                        print('     - ' + e)
                else:
                    print('ok   %-44s %.1fs' % (n, dt))
                for nt in t.notes:
                    print('     NOTE: ' + nt)
                if a.v or t.errs:
                    for i, r in enumerate(t.runs):
                        if a.v or t.errs:
                            print('     --- run %d rc=%s %.1fs ---' % (i + 1, r.rc, r.elapsed))
                            for l in r.lines[-25:]:
                                print('     | ' + l)
                            if r.err.strip():
                                print('     ! stderr: ' + r.err.strip()[-300:].replace('\n', '\n     ! '))
                if a.keep:
                    print('     kept: ' + t.tmp)
        print('\n%d scenarios, %d failed' % (len(scs), failed))
        return 1 if failed else 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
