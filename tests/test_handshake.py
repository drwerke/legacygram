#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""End-to-end test of build/tgl_probe against the fake MTProto server (tests/mtproto_server.py).

Usage: python3 tests/test_handshake.py [-v] [-k substring] [--probe PATH]
Exit 0 if all scenarios pass, 1 otherwise.
"""
import argparse
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import mtproto_server as ms  # noqa: E402

PROBE_TIMEOUT = 90
SAN = re.compile(r'AddressSanitizer|runtime error|UndefinedBehaviorSanitizer|Segmentation|Aborted')

HS = {-6, -7}            # PROTO / SECURITY
ENC = {-5, -6, -7}       # TIMEOUT / PROTO / SECURITY (the client may silently drop an invalid packet)


def build_scenarios(fx):
    s = []
    ok = lambda name, **kw: s.append(dict(name=name, kind='ok', **kw))
    bad = lambda name, mut, codes, stage, **kw: s.append(
        dict(name=name, kind='fail', server=dict(mutation=mut), codes=codes, max_stage=stage, **kw))
    gs = fx['valid_g']
    ok('happy', server={'g': gs[0]})
    for g in gs[1:]:
        ok('happy_g%d' % g, server={'g': g})
    ok('happy_ffdhe2048_g2', server={'prime': fx['p2'], 'g': 2})
    ok('solo_container', server={'container': True, 'gzip': False})
    ok('solo_gzip', server={'gzip': True})
    ok('container_gzip', server={'container': True})
    ok('bad_server_salt_iniziale', server={'bad_salt': True}, expect_events=['bad_server_salt'])
    ok('dh_gen_retry_x1', server={'retries': 1}, expect_attempts=2)
    ok('clock_server_+1h', server={'clock_offset': 3600})
    ok('clock_server_-1h', server={'clock_offset': -3600})
    ok('tutto_insieme', server={'container': True, 'bad_salt': True, 'retries': 1, 'clock_offset': 3600})
    # hostile: handshake
    bad('transport_errore_-404', 'transport_404', {-9}, 'connect')
    bad('nonce_wrong_resPQ', 'res_pq_nonce', HS, 'pq')
    bad('unknown_fingerprint', 'unknown_fp', HS, 'pq')
    bad('nonce_wrong_DH_params', 'dhp_nonce', HS, 'req_dh')
    bad('server_nonce_wrong_DH_params', 'dhp_server_nonce', HS, 'req_dh')
    bad('nonce_wrong_DH_inner', 'inner_nonce', HS, 'req_dh')
    bad('server_nonce_wrong_DH_inner', 'inner_server_nonce', HS, 'req_dh')
    bad('nonce_wrong_dh_gen', 'dhgen_nonce', HS, 'authkey')
    bad('server_nonce_wrong_dh_gen', 'dhgen_server_nonce', HS, 'authkey')
    bad('dh_prime_not_prime', 'prime_composite', HS, 'req_dh')
    bad('dh_prime_unsafe', 'prime_unsafe', HS, 'req_dh')
    bad('g_=1', 'g_range1', HS, 'req_dh')
    bad('g_=8', 'g_range8', HS, 'req_dh')
    s.append(dict(name='g=7_non_residuo_quadratico(ffdhe2048)', kind='fail', server=dict(prime=fx['p2'], g=7),
                  codes=HS, max_stage='req_dh'))
    bad('g_a=1', 'ga_1', HS, 'req_dh')
    bad('g_a=p-1', 'ga_pm1', HS, 'req_dh')
    bad('g_a<2^1984', 'ga_small', HS, 'req_dh')
    bad('g_a>p-2^1984', 'ga_big', HS, 'req_dh')
    bad('g_a>=p', 'ga_ge_p', HS, 'req_dh')
    bad('sha1_answer_wrong', 'answer_hash', HS, 'req_dh')
    bad('new_nonce_hash1_wrong', 'nnh', HS, 'authkey')
    s.append(dict(name='new_nonce_hash2_wrong(retry)', kind='fail', server=dict(mutation='nnh_retry', retries=1),
                  codes=HS, max_stage='authkey'))
    bad('dh_gen_fail', 'dhgen_fail', HS, 'set_client')
    # hostile: encrypted phase (all server->client packets are altered)
    for name, mut in [('msg_key_corrupt', 'enc_msg_key'), ('session_id_wrong', 'enc_session'),
                      ('ciphertext_corrupt', 'enc_ciphertext'), ('auth_key_id_wrong', 'enc_key_id'),
                      ('msg_key_without_padding', 'enc_msgkey_nopad'), ('padding_>1024', 'enc_pad_long')]:
        bad(name, mut, ENC, 'encrypted', enc=True)
    return s


def run_probe(probe, port, keyfile):
    cmd = [probe, '--host', '127.0.0.1', '--port', str(port), '--dc', '2', '--key-file', keyfile]
    try:
        p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=PROBE_TIMEOUT)
        return p.returncode, p.stdout.decode('utf-8', 'replace')
    except subprocess.TimeoutExpired as e:
        return None, (e.stdout or b'').decode('utf-8', 'replace')


IGNORE = []


def run_scenario(sc, fx, probe):
    kw = dict(sc.get('server', {}))
    srv = ms.MtprotoServer(fx['rsa'], kw.pop('prime', fx['p']), kw.pop('g', fx['valid_g'][0]),
                           unsafe_prime=fx['unsafe'], **kw)
    port = srv.start()
    try:
        rc, out = run_probe(probe, port, fx['rsa']['keyfile'])
    finally:
        srv.stop()
    errs, warns = [], []
    if rc is None:
        errs.append('probe timeout (%ds)' % PROBE_TIMEOUT)
    elif SAN.search(out) or rc < 0 or rc > 1:
        errs.append('crash/sanitizer (rc=%s)' % rc)
    real = [v for v in srv.violations if not any(i in v for i in IGNORE)]
    if len(real) != len(srv.violations):
        warns.append('IGNORED: ' + '; '.join(v for v in srv.violations if v not in real)[:200])
    if real:
        errs.append('the CLIENT violates the protocol: ' + '; '.join(real[:4]))
    m_auth = re.search(r'^AUTH OK key_id=([0-9a-f]{16})\s*$', out, re.M)
    m_cfg = re.search(r'^CONFIG OK this_dc=(\d+) test=([01]) date=(\d+) dcs=(\d+)\s*$', out, re.M)
    has_ping = re.search(r'^PING OK\s*$', out, re.M) is not None
    m_fail = re.search(r'^FAIL (\S+) (-?\d+)', out, re.M)
    if sc['kind'] == 'ok':
        if rc != 0:
            errs.append('exit %s (expected 0)' % rc)
        if not m_auth:
            errs.append('missing "AUTH OK key_id=<16 hex>"')
        elif srv.key_id is None or int(m_auth.group(1), 16) != srv.key_id:
            errs.append('client key_id %s != server %s' % (m_auth.group(1), '%016x' % (srv.key_id or 0)))
        if not has_ping or 'ping' not in srv.served:
            errs.append('PING not completed (client=%s server=%s)' % (has_ping, 'ping' in srv.served))
        if not m_cfg or 'config' not in srv.served:
            errs.append('CONFIG not completed')
        else:
            tdc, tm, date, dcs = map(int, m_cfg.groups())
            if (tdc, tm, dcs) != (srv.dc, 0, srv.n_dcs) or date != srv.config_date:
                errs.append('CONFIG differs from the one sent: %s (expected this_dc=%d test=0 date=%s dcs=%d)' %
                            (m_cfg.group(0), srv.dc, srv.config_date, srv.n_dcs))
        for ev in sc.get('expect_events', []):
            if ev not in srv.events:
                errs.append('missing server event: ' + ev)
        if 'expect_attempts' in sc and getattr(srv, 'attempts', None) != sc['expect_attempts']:
            errs.append('DH attempts %s, expected %s' % (getattr(srv, 'attempts', None), sc['expect_attempts']))
        if srv.clock_offset and srv.bad_msg_sent:
            warns.append('with a shifted clock the client used a wrong msg_id and corrected itself only via '
                         'bad_msg_notification (%d times)' % srv.bad_msg_sent)
    else:
        if rc == 0:
            errs.append('the client ACCEPTED (exit 0): %s' % out.strip().replace('\n', ' | ')[:200])
        elif rc is not None and not m_fail:
            errs.append('no "FAIL <phase> <code>" line')
        if m_fail and int(m_fail.group(2)) not in sc['codes']:
            errs.append('code %s not among the expected %s' % (m_fail.group(0), sorted(sc['codes'])))
        if not sc.get('enc') and m_auth:
            errs.append('printed AUTH OK despite the hostile server')
        if sc.get('enc') and (has_ping or m_cfg):
            errs.append('altered answer accepted (PING/CONFIG OK)')
        if ms.STAGES.index(srv.stage) > ms.STAGES.index(sc['max_stage']):
            errs.append('the client went on up to "%s" (maximum allowed "%s")' % (srv.stage, sc['max_stage']))
    return errs, warns, out, rc, srv


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('-v', action='store_true')
    ap.add_argument('-k', default='')
    ap.add_argument('--probe', default=os.path.join(ROOT, 'build', 'tgl_probe'))
    ap.add_argument('-j', type=int, default=6)
    ap.add_argument('-i', action='append', default=[], help='ignore (but print as IGNORED) client violations containing this string')
    a = ap.parse_args()
    IGNORE[:] = a.i
    if not os.access(a.probe, os.X_OK):
        print('ERROR: %s missing or not executable (make build/tgl_probe)' % a.probe)
        return 1
    tmp = tempfile.mkdtemp(prefix='tgl_hs_')
    try:
        rsa = ms.make_rsa_key(tmp)
        p = ms.modp14(tmp)
        valid = [g for g in range(2, 8) if ms.g_valid_for(p, g)]
        p2 = ms.modp14(tmp, 'ffdhe2048')
        assert not ms.g_valid_for(p2, 7) and ms.g_valid_for(p2, 2)
        fx = dict(rsa=rsa, p=p, p2=p2, valid_g=valid, unsafe=ms.gen_unsafe_prime())
        scs = [s for s in build_scenarios(fx) if a.k in s['name']]
        print('probe=%s  valid g for MODP14: %s' % (a.probe, valid))
        failed = 0
        with concurrent.futures.ThreadPoolExecutor(max_workers=a.j) as ex:
            futs = [(sc, ex.submit(run_scenario, sc, fx, a.probe)) for sc in scs]
            for sc, f in futs:
                try:
                    errs, warns, out, rc, srv = f.result()
                except Exception as e:  # error in the test server: counts as a test failure
                    errs, warns, out, rc, srv = ['test exception: %r' % e], [], '', None, None
                last = ' '.join(out.strip().splitlines()[-1:]) if out.strip() else '(no output)'
                if errs:
                    failed += 1
                    print('FAIL %-34s rc=%s' % (sc['name'], rc))
                    for e in errs:
                        print('     - ' + e)
                    print('     probe: ' + last[:160])
                else:
                    print('ok   %-34s rc=%s  %s' % (sc['name'], rc, last[:80] if sc['kind'] == 'fail' else ''))
                for w in warns:
                    print('     NOTE: ' + w)
                if a.v:
                    print('     --- probe output ---\n' + out)
        print('\n%d scenarios, %d failed' % (len(scs), failed))
        return 1 if failed else 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
