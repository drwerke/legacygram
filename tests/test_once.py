#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Sending view once and timed media: what was marked as disappearing must never leave as an ordinary message, on any path.
Uses the harness and the fake server of tests/test_chats.py. Usage: python3 tests/test_once.py [-v] [-k substring]."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_chats as tc  # noqa: E402
from test_chats import U, open_chat, msg_rows, fpath, read_bytes, mkjpeg  # noqa: E402

tc.SCENARIOS[:] = []
scenario = tc.scenario
ONCE = 0x7fffffff


def setup(t, env=None, **kw):
    srv, key = tc.media_setup(t, **kw)
    srv.add_message(key, 'hi', push=False)
    c = t.start(env=env)
    open_chat(c, key)
    return srv, key, c


def photo(t, c, caption=''):
    """A pending photo; returns (local id, its bytes)."""
    data = mkjpeg(320, 240, pad=50000, meta=False, seed=7)
    open(fpath(t, 'p.jpg'), 'wb').write(data)
    return int(c.cmd('pbegin %s %s' % (fpath(t, 'p.jpg'), caption)).kv('PBEGIN')['local']), data


def voice(t, c):
    data = tc.vmake(t, c, 'a.ogg', 3000)
    return int(c.cmd('vbegin %s' % fpath(t, 'a.ogg')).kv('VBEGIN')['local']), data


def video(t, c, round_=0, name='v.mp4'):
    data = tc.video_files(t, 150000, name)
    return tc.vid_begin(t, c, name, round_=round_, w=400, h=400 if round_ else 300), data


def ttl(c, loc, secs):
    return c.cmd('ttl %d %d' % (loc, secs)).rc('TTL')


def held(c, loc):
    return int(c.cmd('ttl %d 0' % loc).kv('TTL')['now'])


def gone(t, c, srv, data, what, n=1):
    """The sent row holds no reference to the content and the store holds none of its bytes."""
    rows = msg_rows(c)[-n:]
    for r in rows:
        t.eq((r['state'], r['out'], r['photo'], r['voice'], r.get('video', 0)), (0, 1, 0, 0, 0), what + ': no media in the row')
        t.check(r['ttl'] > 0, '%s: the row is a disappearing one: %r' % (what, r))
    c.cmd('snapdump %s' % fpath(t, 'snap'))
    snap = read_bytes(fpath(t, 'snap'))
    t.check(data[:64] not in snap and data[-64:] not in snap, what + ': content left in the snapshot')


@scenario('once_wire_all_kinds')
def sc_wire(t):
    srv, key, c = setup(t)
    for secs in (ONCE, 10):
        loc, data = photo(t, c, 'words')
        t.eq((ttl(c, loc, secs), held(c, loc)), (0, secs), 'photo accepts %d' % secs)
        t.eq(c.cmd('perform %d' % loc).rc('PERFORM'), 0, 'photo sent')
        t.eq(srv.media_ttls[-1], secs, 'photo ttl on the wire')
        t.eq(srv.sent_photos[-1]['caption'], 'words', 'caption kept')
        gone(t, c, srv, data, 'photo')
        t.eq(c.cmd('pdata %d %s' % (loc, fpath(t, 'x'))).kv('PDATA')['ok'], '0', 'no picture held')
    for secs, rnd in ((ONCE, 0), (60, 0), (ONCE, 1)):
        loc, data = video(t, c, rnd)
        t.eq(ttl(c, loc, secs), 0, 'video accepts %d' % secs)
        t.eq(c.cmd('perform %d' % loc).rc('PERFORM'), 0, 'video sent')
        t.eq(srv.media_ttls[-1], secs, 'video ttl on the wire')
        t.check(not os.path.exists(fpath(t, 'v.mp4')), 'temporary file deleted')
        gone(t, c, srv, data, 'video')
    loc, data = voice(t, c)
    t.eq(ttl(c, loc, ONCE), 0, 'voice accepts once')
    t.eq(c.cmd('perform %d' % loc).rc('PERFORM'), 0, 'voice sent')
    t.eq(srv.media_ttls[-1], ONCE, 'voice ttl on the wire')
    gone(t, c, srv, data, 'voice')
    t.check(None not in srv.media_ttls and len(srv.media_ttls) == 6, 'all six disappearing: %r' % srv.media_ttls)
    # nothing is remembered for the next one
    loc, _ = photo(t, c)
    t.eq((held(c, loc), c.cmd('perform %d' % loc).rc('PERFORM'), srv.media_ttls[-1]), (0, 0, None), 'the next one is ordinary')
    c.close()


@scenario('once_retry_reconnect')
def sc_retry(t):
    srv, key, c = setup(t, env={'TGL_CHATS_TIMEOUT_MS': '1500'})
    # refused by the server: the ordinary failed state, and the retry says it again
    loc, _ = photo(t, c)
    ttl(c, loc, 30)
    srv.media_errors.append('TTL_MEDIA_INVALID')
    t.check(c.cmd('perform %d' % loc).rc('PERFORM') != 0, 'refused')
    t.eq((msg_rows(c)[-1]['state'], held(c, loc)), (2, 30), 'failed, still disappearing')
    t.eq(c.cmd('perform %d' % loc).rc('PERFORM'), 0, 'retry')
    # parts the server forgot: a new upload, the same choice
    loc, _ = photo(t, c)
    ttl(c, loc, ONCE)
    srv.media_errors.append('FILE_PART_0_MISSING')
    t.check(c.cmd('perform %d' % loc).rc('PERFORM') != 0, 'parts missing')
    t.eq(c.cmd('perform %d' % loc).rc('PERFORM'), 0, 'uploaded again')
    # the connection goes during the upload, and during sendMedia itself
    for method, name in (('upload.saveFilePart', 'w.mp4'), ('messages.sendMedia', 'x.mp4')):
        loc, _ = video(t, c, 1, name)
        ttl(c, loc, ONCE)
        srv.add_fault(method, ('drop',))
        t.check(c.cmd('perform %d' % loc).rc('PERFORM') != 0, 'dropped at ' + method)
        t.eq(c.cmd('reconnect').rc('RECONNECT'), 0, 'reconnected')
        t.eq(c.cmd('perform %d' % loc).rc('PERFORM'), 0, 'sent after ' + method)
    t.check(len(srv.media_ttls) >= 6 and srv.media_ttls[:2] == [30, 30] and set(srv.media_ttls[2:]) == {ONCE},
            'every request disappearing: %r' % srv.media_ttls)
    c.close()


@scenario('once_restart')
def sc_restart(t):
    srv, key, c = setup(t)
    p, data = photo(t, c, 'kept')
    ttl(c, p, 10)
    v, _ = voice(t, c)
    ttl(c, v, ONCE)
    vid, _ = video(t, c)
    ttl(c, vid, ONCE)
    c.cmd('vstep %d' % p)                                  # one part of the photo is already there
    c.cmd('savecache')
    c.close()
    t.eq(srv.media_ttls, [], 'nothing sent before the restart')
    c = t.attach()
    open_chat(c, key)
    t.eq((held(c, p), held(c, v), held(c, vid)), (10, ONCE, 0), 'the choice comes back; the video is gone with its file')
    t.eq([x['state'] for x in msg_rows(c) if x['state']], [2, 2], 'both failed, to be retried')
    t.eq((c.cmd('perform %d' % p).rc('PERFORM'), c.cmd('perform %d' % v).rc('PERFORM')), (0, 0), 'retried')
    t.eq(srv.media_ttls, [10, ONCE], 'still disappearing')
    c.cmd('stale')
    c.cmd('sync')
    open_chat(c, key)
    gone(t, c, srv, data, 'after the restart', 2)
    c.close()


@scenario('once_refused_combinations')
def sc_refused(t):
    srv, key = tc.media_setup(t)
    srv.add_message(key, 'hi', push=False)
    srv.add_user(6000, 'Robot', '', 'robot_bot', bot=True)
    srv.add_message(U(6000), 'beep', push=False)
    srv.add_chat(77, 'Group')
    srv.add_message(('chat', 77), 'x', push=False)
    srv.add_channel(88, 'News', broadcast=True, creator=True)
    srv.add_message(('channel', 88), 'x', push=False)
    c = t.start()
    for peer in ('user %d' % t.acct.uid, 'user 6000', 'group 77', 'channel 88'):
        c.cmd('open ' + peer)
        c.cmd('older')
        loc, _ = photo(t, c)
        t.check(loc > 0, 'pending in ' + peer)
        t.eq((ttl(c, loc, ONCE), held(c, loc)), (-1, 0), 'refused for ' + peer)
        c.cmd('discard %d' % loc)
    open_chat(c, key)
    loc, _ = photo(t, c)
    for secs in (0, -1, 61, 3600):
        t.eq(ttl(c, loc, secs), -1, 'photo refuses %d' % secs)
    c.cmd('vstep %d' % loc)
    t.eq((ttl(c, loc, ONCE), held(c, loc)), (-1, 0), 'refused once the upload has begun')
    c.cmd('discard %d' % loc)
    v, _ = voice(t, c)
    r, _ = video(t, c, 1)
    for loc in (v, r):
        t.eq((ttl(c, loc, 10), ttl(c, loc, 60), held(c, loc)), (-1, -1, 0), 'voice and round only once')
        c.cmd('discard %d' % loc)
    a, _ = photo(t, c)
    t.eq(c.cmd('album %d 5' % a).rc('ALBUM'), 0, 'joins an album')
    t.eq(ttl(c, a, ONCE), -1, 'refused in an album')
    c.cmd('discard %d' % a)
    a, _ = photo(t, c)
    ttl(c, a, ONCE)
    t.check(c.cmd('album %d 6' % a).rc('ALBUM') != 0, 'a disappearing one joins no album')
    c.cmd('discard %d' % a)
    open(fpath(t, 'f.bin'), 'wb').write(b'x' * 100)
    f = int(c.cmd('fbegin - 0 %s|f.bin|application/octet-stream|||0 0' % fpath(t, 'f.bin')).kv('FBEGIN')['local'])
    t.check(f > 0, 'file pending')
    t.eq(ttl(c, f, ONCE), -1, 'refused for a file')
    c.cmd('discard %d' % f)
    text = c.cmd('add words')
    t.eq(ttl(c, int(text.kv('ADD').get('local', 0)), ONCE), -1, 'refused for a text')
    t.eq(ttl(c, 999999, ONCE), -1, 'unknown message')
    t.eq(srv.media_ttls, [], 'nothing was sent')
    c.close()


if __name__ == '__main__':
    sys.exit(tc.main())
