#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Formatting and reactions end to end: core/tgl_chats.c and core/tgl_chats_react.c through `build/tgl_login repl` and the fake
server (tests/chats_server.py + tests/rich_server.py). Usage: python3 tests/test_rich.py [-v] [-k substring]."""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_chats as tc  # noqa: E402
import rich_server  # noqa: E402
from test_chats import U, G, C  # noqa: E402

tc.SCENARIOS[:] = []
scenario = tc.scenario
rich_server.install()

# type numbers of core/tgl_fmt.h
BOLD, ITALIC, UNDERLINE, STRIKE, CODE, PRE, QUOTE, SPOILER, TEXT_URL, URL = range(1, 11)
MENTION_NAME = 15
UP, HEART, FIRE, VIP = rich_server.EMOJI[:4]


def ent(kind, off, length, **kw):
    return dict({'_': 'messageEntity' + kind, 'offset': off, 'length': length}, **kw)


def row(c, mid):
    return tc.msg_by_id(c, mid)


def fmt(c, mid):
    return row(c, mid)['fmt']


def server(t):
    srv = t.server()
    srv.rx_calls = []
    srv.add_user(5000, 'Ann', 'A', 'ann')
    srv.add_user(5001, 'Bob', 'B', 'bob')
    return srv


@scenario('fmt_received_and_restart')
def sc_received(t):
    srv = server(t)
    A = U(5000)
    text = 'a \U0001F600 bold link secret code'
    ents = [ent('Bold', 5, 4), ent('TextUrl', 10, 4, url='https://example.org/x'), ent('Spoiler', 15, 6), ent('Code', 22, 4),
            ent('Italic', 3, 1),                                        # inside the surrogate pair: widened to it
            ent('Underline', 100, 3), ent('Strike', 0, 0)]              # outside, empty: dropped
    m = srv.add_message(A, text, push=False, extra={'entities': ents})
    c = t.start()
    tc.open_full(c, A)
    want = '2:2:2;1:5:4;9:10:4:https://example.org/x;8:15:6;5:22:4'
    t.eq(fmt(c, m['id']), want, 'entities of the history')
    live = srv.new_message(A, 'live one', from_id=5000, extra={'entities': [ent('Italic', 0, 4)]})
    c.cmd('poll 300')
    t.eq(fmt(c, live['id']), '2:0:4', 'entities of an update')
    c.close()
    c2 = t.start(sync=False)
    c2.cmd('open user 5000')
    t.eq((fmt(c2, m['id']), fmt(c2, live['id'])), (want, '2:0:4'), 'kept in the snapshot')


@scenario('fmt_markers_edit_copy')
def sc_kept(t):
    srv = server(t)
    A = U(5000)
    srv.add_message(A, 'hello', push=False)
    c = t.start()
    tc.open_full(c, A)
    t.eq(c.cmd('send **big** and `code` x__y__z').rc('SEND'), 0, 'send with markers')
    m = srv.msgs[A][-1]
    t.eq(m['message'], 'big and code x__y__z', 'markers removed, the identifier is left alone')
    t.eq([(e['_'], e['offset'], e['length']) for e in m['entities']],
         [('messageEntityBold', 0, 3), ('messageEntityCode', 8, 4)], 'entities sent')
    c.cmd('poll 200')
    t.eq(fmt(c, m['id']), '1:0:3;5:8:4', 'and shown')
    t.eq(c.cmd('edit %d big words and code x__y__z' % m['id']).rc('EDIT'), 0, 'edit')
    t.eq([(e['offset'], e['length']) for e in m['entities']], [(0, 3), (14, 4)], 'moved with the text')
    t.eq(fmt(c, m['id']), '1:0:3;5:14:4', 'in the view')
    t.eq(c.cmd('edit %d words only' % m['id']).rc('EDIT'), 0, 'the formatted parts are removed')
    t.eq(m.get('entities', []), [], 'nothing left to send')
    src = srv.add_message(A, 'a fine day', push=True, from_id=5000, extra={'entities': [ent('Bold', 2, 4)]})
    c.cmd('poll 300')
    t.eq(c.cmd('copy %d' % src['id']).rc('COPY'), 0, 'copy')
    t.eq(c.cmd('send a fine day').rc('SEND'), 0, 'paste')
    t.eq([(e['_'], e['offset'], e['length']) for e in srv.msgs[A][-1].get('entities', [])], [('messageEntityBold', 2, 4)],
         'the pasted copy keeps its formatting')
    t.eq(c.cmd('send something else').rc('SEND'), 0, 'other text')
    t.eq(srv.msgs[A][-1].get('entities', []), [], 'and only that')


@scenario('react_choose_and_undo')
def sc_react(t):
    srv = server(t)
    A = U(5000)
    m = srv.add_message(A, 'hi', push=False)
    rich_server.set_reactions(srv, A, m['id'], {HEART: [5000]})
    c = t.start()
    tc.open_full(c, A)
    t.eq(row(c, m['id'])['rx'], HEART + '*1', 'counts shown')
    t.eq(c.cmd('rxallowed').first('ALLOWED').split('\t')[0], 'ALLOWED n=-1', 'nothing known yet')
    lst = c.cmd('rxload').first('ALLOWED')
    t.eq(lst.split('list=')[1].split(' '), [UP, HEART, FIRE, rich_server.EMOJI[4]], 'all but the paying ones')
    c.cmd('rxload')
    t.eq(len([x for x in srv.rx_calls if x[0] == 'available']), 1, 'asked once')
    t.eq(c.cmd('rx %d %s' % (m['id'], UP)).rc('RX'), 0, 'react')
    t.eq((srv.rx_calls[-1][3], row(c, m['id'])['rx']), ([UP], '%s*1;%s*1!' % (HEART, UP)), 'ours added')
    t.eq(c.cmd('rx %d %s' % (m['id'], HEART)).rc('RX'), 0, 'another one')
    t.eq((srv.rx_calls[-1][3], row(c, m['id'])['rx']), ([HEART], HEART + '*2!'), 'it replaces the first')
    t.eq(c.cmd('rx %d %s' % (m['id'], HEART)).rc('RX'), 0, 'tap ours')
    t.eq((srv.rx_calls[-1][3], row(c, m['id'])['rx']), ([], HEART + '*1'), 'removed')
    srv.rx_error = 'REACTION_INVALID'
    t.eq(c.cmd('rx %d %s' % (m['id'], FIRE)).rc('RX'), -8, 'refused')
    t.eq(row(c, m['id'])['rx'], HEART + '*1', 'as before')
    srv.rx_error = None
    c.cmd('rxbegin %d %s' % (m['id'], FIRE))
    t.eq(row(c, m['id'])['rx'], '%s*1;%s*1!' % (HEART, FIRE), 'shown at once')
    c.cmd('rxundo %d' % m['id'])
    t.eq(row(c, m['id'])['rx'], HEART + '*1', 'undone when it cannot be sent')
    rich_server.set_reactions(srv, A, m['id'], {HEART: [5000], UP: [5000]}, push=True)
    c.cmd('poll 300')
    t.eq(row(c, m['id'])['rx'], '%s*1;%s*1' % (HEART, UP), 'updated live')
    c.close()
    c2 = t.start(sync=False)
    c2.cmd('open user 5000')
    t.eq(row(c2, m['id'])['rx'], '%s*1;%s*1' % (HEART, UP), 'kept in the snapshot')


@scenario('react_group_channel_who')
def sc_group(t):
    srv = server(t)
    srv.add_chat(700, 'Team', member_ids=[srv.me, 5000, 5001])
    srv.chats[700]['reactions'] = [HEART, FIRE]
    g = srv.add_message(G(700), 'hi', push=False, from_id=5000)
    rich_server.set_reactions(srv, G(700), g['id'], {HEART: [5000], FIRE: [5001]})
    srv.add_channel(800, 'News', broadcast=True)
    p = srv.add_message(C(800), 'post', push=False)
    rich_server.set_reactions(srv, C(800), p['id'], {UP: [5000]})
    srv.add_channel(801, 'Quiet', broadcast=True)
    srv.add_message(C(801), 'post', push=False)
    c = t.start()
    tc.open_full(c, G(700))
    t.eq(c.cmd('rxload').first('ALLOWED').split('list=')[1].split(' '), [HEART, FIRE], "the group's list")
    t.eq(row(c, g['id'])['rxlist'], 1, 'who reacted can be asked')
    r = c.cmd('rxwho %d' % g['id'])
    t.eq(r.first('RXWHO'), 'RXWHO rc=0 n=2 total=2', 'the list')
    t.eq(sorted((int(x.split()[1][3:]), x.split('emoji=')[1]) for x in r.lines if x.startswith('WHO ')),
         [(5000, HEART), (5001, FIRE)], 'who and with what')
    t.eq(c.cmd('rxpoll').first('RXPOLL'), 'RXPOLL v=1', 'counts asked for in a group')
    t.check(g['id'] in srv.rx_calls[-1][2], 'for the messages on screen')
    t.eq(c.cmd('rxpoll').first('RXPOLL'), 'RXPOLL v=0', 'not again at once')
    srv.channels[800]['reactions'] = 'all'
    tc.open_full(c, C(800))
    t.eq(row(c, p['id'])['rx'], UP + '*1', 'channel counts')
    t.check(c.cmd('rxload').first('ALLOWED').startswith('ALLOWED n=4'), 'channel: every reaction')
    t.eq(c.cmd('rx %d %s' % (p['id'], UP)).rc('RX'), 0, 'react in a channel')
    t.eq(row(c, p['id'])['rx'], UP + '*2!', 'counted')
    tc.open_full(c, C(801))
    t.check(c.cmd('rxload').first('ALLOWED').startswith('ALLOWED n=0'), 'reactions off there')


if __name__ == '__main__':
    sys.exit(tc.main())
