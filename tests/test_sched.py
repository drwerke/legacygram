#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""End-to-end tests of core/tgl_sched.c through `build/tgl_login repl` and the fake server (tests/sched_server.py).
Usage: python3 tests/test_sched.py [-v] [-k substring] (as tests/test_chats.py, whose harness it uses)."""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_chats as tc  # noqa: E402
import sched_server as ss  # noqa: E402
from test_chats import U, Res, events_of  # noqa: E402

tc.SCENARIOS[:] = []
scenario = tc.scenario
SELF_ERR_TIME, ERR_GONE, ERR_RPC = -70, -72, -8


def setup(t):
    srv = t.server()
    keys = tc.fill_users(srv, 3)
    return srv, keys


def s(c, line):
    return int(c.cmd('s ' + line).kv('S ').get('rc', 999))


def lst(c, peer):
    r = c.cmd('s list ' + peer)
    return r.kv('LIST '), Res.rows(r.lines, 'ITEM')


def ids(items):
    return [int(i['id']) for i in items]


def peer(key):
    return '%s %d' % key


def history(c):
    return [(m['id'], m['text']) for m in c.cmd('msgs').msgs()]


@scenario('schedule_list_and_not_modified')
def sc_schedule(t):
    srv, keys = setup(t)
    k = keys[0]
    c = t.start()
    c.cmd('open user %d' % k[1])
    c.cmd('older')
    before = history(c)
    t.eq(lst(c, peer(k))[0]['needs'], '1', 'never read')
    t.eq(s(c, 'load ' + peer(k)), 0, 'load')
    t.eq(lst(c, peer(k))[0]['n'], '0', 'nothing yet')
    t.eq(s(c, 'send %s 3600 0 see **you** soon' % peer(k)), 0, 'send')
    head, items = lst(c, peer(k))
    t.eq((head['n'], items[0]['text'], int(items[0]['fmt'])), ('1', 'see you soon', 1), 'listed, with its bold word')
    t.eq(history(c), before, 'the history did not change')
    t.eq(srv.sched[k][0]['message'], 'see you soon', 'on the server')
    t.eq(len(srv.msgs[k]), len(before), 'no ordinary message')
    t.eq(s(c, 'load ' + peer(k)), 0, 'reload')
    t.eq(s(c, 'load ' + peer(k)), 0, 'reload, unchanged')
    calls = [q for m, q in srv.scalls if m == 'history']
    t.check(calls[0]['hash'] == 0 and calls[-1]['hash'] != 0, 'the hash of what is held is sent: %r' % calls)
    t.eq(lst(c, peer(k))[0]['n'], '1', 'kept after notModified')


@scenario('send_now_edit_delete')
def sc_actions(t):
    srv, keys = setup(t)
    k = keys[0]
    c = t.start()
    c.cmd('open user %d' % k[1])
    c.cmd('older')
    s(c, 'load ' + peer(k))
    for i, text in enumerate(('one', 'two', 'three')):
        t.eq(s(c, 'send %s %d 0 %s' % (peer(k), 1000 * (i + 1), text)), 0, 'send ' + text)
    _, items = lst(c, peer(k))
    a, b, d = ids(items)
    before = history(c)
    t.eq(s(c, 'sendnow %s %d' % (peer(k), a)), 0, 'send now')
    _, items = lst(c, peer(k))
    t.eq(ids(items), [b, d], 'gone from the list')
    after = history(c)
    t.eq(len(after), len(before) + 1, 'exactly one new message in the chat')
    t.eq(after[-1][1], 'one', 'the sent one')
    c.cmd('sync')
    t.eq(history(c), after, 'still once after a sync')
    t.eq(s(c, 'edit %s %d 0 two, changed' % (peer(k), b)), 0, 'edit text')
    t.eq(s(c, 'edit %s %d 9000' % (peer(k), b)), 0, 'reschedule')
    _, items = lst(c, peer(k))
    t.eq(ids(items), [d, b], 'order by the new date')
    t.eq(items[1]['text'], 'two, changed', 'the text stayed through the reschedule')
    t.eq(history(c), after, 'editing did not touch the history')
    t.eq(s(c, 'del %s %d' % (peer(k), d)), 0, 'delete')
    t.eq(ids(lst(c, peer(k))[1]), [b], 'deleted')
    srv.sched[k] = []                                          # gone on the server without us hearing of it
    t.eq(s(c, 'del %s %d' % (peer(k), b)), ERR_GONE, 'already gone')
    t.eq(lst(c, peer(k))[0]['needs'], '1', 'the list is read again')


@scenario('updates_from_elsewhere_and_auto_send')
def sc_updates(t):
    srv, keys = setup(t)
    k = keys[0]
    c = t.start()
    c.cmd('open user %d' % k[1])
    c.cmd('older')
    s(c, 'load ' + peer(k))
    before = history(c)
    m = ss.make(srv, k, 'from the other phone', int(time.time()) + 500)
    srv.push_updates(srv.wrap_updates([ss.new_update(m)], [k]))
    c.cmd('poll 300')
    t.eq(lst(c, peer(k))[0]['n'], '1', 'seen')
    t.eq(history(c), before, 'not in the chat')
    t.eq(len(events_of(c)[1]), 0, 'no notification')
    srv.push_updates(srv.wrap_updates(ss.go_out(srv, k, m['id']), [k]))
    c.cmd('poll 300')
    t.eq(lst(c, peer(k))[0]['n'], '0', 'it went out')
    after = history(c)
    t.eq(len(after), len(before) + 1, 'once in the chat')
    t.eq(len(events_of(c)[1]), 0, 'our own message: silent')


@scenario('saved_messages_reminder')
def sc_reminder(t):
    srv, keys = setup(t)
    c = t.start()
    me = ('user', srv.me)
    t.eq(s(c, 'load ' + peer(me)), 0, 'load')
    t.eq(s(c, 'send %s 60 0 call mum' % peer(me)), 0, 'reminder set')
    mid = int(lst(c, peer(me))[1][0]['id'])
    events_of(c)
    srv.push_updates(srv.wrap_updates(ss.go_out(srv, me, mid), [me]))
    c.cmd('poll 300')
    _, evs = events_of(c)
    t.eq(len(evs), 1, 'the reminder notifies: %r' % evs)


@scenario('when_online_and_refusals')
def sc_online(t):
    srv, keys = setup(t)
    k = keys[0]
    srv.users[k[1]]['status'] = {'_': 'userStatusOffline', 'was_online': int(time.time()) - 100}
    srv.users[keys[1][1]]['status'] = {'_': 'userStatusRecently'}
    c = t.start()
    s(c, 'load ' + peer(k))
    t.eq(lst(c, peer(k))[0]['online'], '1', 'status visible')
    t.eq(lst(c, peer(keys[1]))[0]['online'], '0', 'status hidden')
    t.eq(s(c, 'send %s online 0 when you are there' % peer(k)), 0, 'send when online')
    t.eq(int(lst(c, peer(k))[1][0]['date']), ss.ONLINE, 'the special date')
    t.check(s(c, 'send %s online 0 no' % peer(keys[1])) != 0, 'refused without status')
    n = len(srv.scalls)
    t.eq(s(c, 'send %s -100 0 past' % peer(k)), SELF_ERR_TIME, 'the past')
    t.eq(s(c, 'send %s 40000000 0 far' % peer(k)), SELF_ERR_TIME, 'over a year')
    t.eq(len(srv.scalls), n, 'nothing was asked')
    srv.serrors = {'send': 'SCHEDULE_TOO_MUCH'}
    t.eq(s(c, 'send %s 100 0 too many' % peer(k)), ERR_RPC, 'server refusal')
    t.eq(lst(c, peer(k))[0]['n'], '1', 'nothing added')


@scenario('lost_answer_is_not_scheduled_twice')
def sc_lost(t):
    srv, keys = setup(t)
    k = keys[0]
    c = t.start()
    s(c, 'load ' + peer(k))
    srv.serrors = {'send': 'RANDOM_ID_DUPLICATE'}
    t.eq(s(c, 'send %s 500 0 hello' % peer(k)), 0, 'a duplicate answer means it had arrived')
    t.eq(lst(c, peer(k))[0]['needs'], '1', 'the list is read again')


@scenario('silent_send')
def sc_silent(t):
    srv, keys = setup(t)
    k = keys[0]
    c = t.start()
    c.cmd('open user %d' % k[1])
    c.cmd('older')
    c.cmd('s silent')
    c.cmd('send quietly')
    c.cmd('send loud again')
    t.eq(srv.__dict__.get('silent_sends'), ['quietly'], 'only the one asked for')


if __name__ == '__main__':
    sys.exit(tc.main())
