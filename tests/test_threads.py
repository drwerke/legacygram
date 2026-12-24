#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Comments under channel posts and reply threads end to end: core/tgl_chats.c with tgl_chats_thread.inc through
`build/tgl_login repl` and the fake server (tests/chats_server.py + tests/threads_server.py).
Usage: python3 tests/test_threads.py [-v] [-k substring]."""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_chats as tc  # noqa: E402
import threads_server as th  # noqa: E402
import polls_server as ps  # noqa: E402
from test_chats import U, C  # noqa: E402

tc.SCENARIOS[:] = []
scenario = tc.scenario
ps.install()
th.install()

NEWS, TALK = 800, 900


def server(t, **group):
    srv = t.server()
    th.setup(srv)
    srv.polls, srv.poll_calls = {}, []
    srv.add_user(5000, 'Ann', 'A', 'ann')
    srv.add_user(5001, 'Bob', 'B', 'bob')
    srv.add_user(5002, 'Cid', 'C', 'cid')
    srv.add_channel(NEWS, 'News', broadcast=True)
    srv.add_channel(TALK, 'Talk', megagroup=True, **group)
    return srv


def post(srv, text='Big news', n=0, **kw):
    p, root = th.add_post(srv, NEWS, TALK, text, **kw)
    cm = [th.add_comment(srv, TALK, root['id'], 'c%d' % i, uid=5000 + i % 3) for i in range(n)]
    return p, root, cm


def noise(srv, text='chatter', **kw):
    return srv.add_message(C(TALK), text, from_id=5001, **dict({'push': False}, **kw))


def ids(c):
    return [m['id'] for m in c.cmd('msgs').msgs() if m['state'] == 0]


def pend(c):
    return [m for m in c.cmd('msgs').msgs() if m['state'] != 0]


def info(c, key, mid):
    d = c.cmd('t info %s %d %d' % (tc.cli_type(key), key[1], mid)).kv('TINFO ')
    return (int(d['has']), int(d['comments']), int(d['count']), int(d['unread']), d['faces'])


def find(c, key, mid):
    return c.cmd('t find %s %d %d' % (tc.cli_type(key), key[1], mid)).kv('TFIND ')


def opened(c):
    return c.cmd('t opened').kv('TOPENED ')


def enter(c, p):
    """The channel is open (as when the user taps the counter), then the thread of post p."""
    tc.open_full(c, C(NEWS))
    d = find(c, C(NEWS), p['id'])
    c.t.eq(d.get('rc'), '0', 'find')
    c.t.eq(c.cmd('t open').rc('TOPEN'), 0, 'open')
    c.cmd('older')
    return d


def rows(c):
    return {d['peer']: d for d in c.cmd('dialogs').dialogs()}


def calls(srv, kind):
    return [x for x in srv.thread_calls if x[0] == kind]


def wait_for(c, what, cond, n=20):
    for _ in range(n):
        if cond():
            return
        c.cmd('poll 200')
    c.t.check(False, 'never: ' + what)


@scenario('find_and_open')
def sc_find(t):
    srv = server(t)
    before = noise(srv, 'before')
    p, root, cm = post(srv, n=4, copies=3)
    empty, eroot, _ = post(srv, 'quiet')
    after = noise(srv, 'after')
    plain = srv.add_message(C(NEWS), 'no comments', push=False, extra={'post': True})
    c = t.start()
    tc.open_full(c, C(NEWS))
    t.eq(info(c, C(NEWS), p['id']), (1, 1, 4, 0, '5000,5002,5001'), 'counter of the post')
    t.eq(info(c, C(NEWS), empty['id']), (1, 1, 0, 0, ''), 'a post nobody commented yet')
    t.eq(info(c, C(NEWS), plain['id'])[0], 0, 'no counter')
    t.eq(find(c, C(NEWS), plain['id'])['rc'], '-1', 'a post without comments')
    t.eq(find(c, U(5000), 3)['rc'], '-1', 'not a channel')
    t.eq(find(c, C(NEWS), 999999)['rc'], '-1', 'a missing post')
    d = find(c, C(NEWS), p['id'])
    t.eq((d['group'], int(d['root']), d['post'], int(d['postid']), d['count'], d['joined'], d['can_write'], d['must_join']),
         ('channel:%d' % TALK, root['id'], 'channel:%d' % NEWS, p['id'], '4', '1', '1', '0'), 'found: the first of the album')
    t.eq(c.cmd('t open').rc('TOPEN'), 0, 'open')
    r = c.cmd('msgs')
    t.eq((r.first('MSGS').split()[2], len(r.msgs())), ('peer=channel:%d' % TALK, 0), 'the group, empty')
    t.eq(c.cmd('older').rc('OLDER'), 0, 'load')
    t.eq(ids(c), [root['id']] + [m['id'] for m in cm], 'the root first, then the comments, nothing else')
    t.check(c.cmd('msgs').first('MSGS').endswith('complete=1'), 'complete')
    t.eq(opened(c)['count'], '4', 'count of the open thread')
    tc.open_full(c, C(TALK))                           # the group itself: its ordinary history
    got = ids(c)
    t.check(before['id'] in got and after['id'] in got and eroot['id'] in got, 'ordinary history: %r' % got)
    t.eq(c.cmd('t opened').rc('TOPENED'), 0, 'no thread any more')
    t.eq(c.cmd('t open').rc('TOPEN'), 0, 'the same thread again')
    c.cmd('older')
    t.eq(ids(c), [root['id']] + [m['id'] for m in cm], 'not mixed with the group\'s remembered history')
    c.cmd('open channel %d' % TALK)
    t.check(before['id'] in ids(c), 'the group\'s history is still remembered')
    c.cmd('t open')
    c.cmd('close')
    t.eq(c.cmd('t opened').rc('TOPENED'), 0, 'close leaves the thread')


@scenario('paging_root_last')
def sc_paging(t):
    srv = server(t)
    p, root, cm = post(srv, n=95)
    c = t.start()
    enter(c, p)
    want = [m['id'] for m in cm]
    got = ids(c)
    t.check(got and got == want[-len(got):] and len(got) < 95, 'newest page without the root: %d' % len(got))
    for _ in range(8):
        if c.cmd('msgs').first('MSGS').endswith('complete=1'):
            break
        c.cmd('older')
    t.eq(ids(c), [root['id']] + want, 'everything, the root first')
    offs = [x[3] for x in calls(srv, 'replies')]
    t.check(offs[0] == 0 and offs[1:] == sorted(offs[1:], reverse=True) and root['id'] not in offs, 'offsets %r' % offs)
    t.eq([x[2] for x in calls(srv, 'replies')], [root['id']] * len(offs), 'always this thread')
    n = len(offs)
    c.cmd('older')
    t.eq(len(calls(srv, 'replies')), n, 'no request once complete')
    extra = th.add_comment(srv, TALK, root['id'], 'while away')
    c.cmd('stale')
    c.cmd('sync')
    t.eq(ids(c), [root['id']] + want + [extra['id']], 'refresh keeps the root first')


@scenario('live_filter_edit_delete')
def sc_live(t):
    srv = server(t)
    p, root, cm = post(srv, n=2)
    other, oroot, _ = post(srv, 'other')
    c = t.start()
    enter(c, p)
    mine = th.add_comment(srv, TALK, root['id'], 'new one', uid=5002, push=True)
    nested = th.add_comment(srv, TALK, root['id'], 'answer', uid=5001, reply_to=mine['id'], push=True)
    chat = noise(srv, 'not a comment', push=True)
    elsewhere = th.add_comment(srv, TALK, oroot['id'], 'other thread', push=True)
    pin = noise(srv, '', service={'_': 'messageActionPinMessage'}, extra={'reply_to': th.header(root['id'])}, push=True)
    wait_for(c, 'the comments', lambda: nested['id'] in ids(c))
    c.cmd('poll 300')
    base = [root['id']] + [m['id'] for m in cm] + [mine['id'], nested['id']]
    t.eq(ids(c), base, 'only the thread')
    t.eq((opened(c)['count'], info(c, C(TALK), root['id'])[2]), ('4', 4), 'counted on the thread and its root')
    t.eq(info(c, C(NEWS), p['id'])[2:], (4, 0, '5001,5002,5000'), 'and on the post')
    t.eq(rows(c)['channel:%d' % TALK]['last_id'], pin['id'], 'the chat list follows the group')
    # an edit and a deletion of comments
    mine['message'], mine['edit_date'] = 'edited', srv.next_date()
    srv.chpts[TALK] += 1
    srv.push_updates(srv.wrap_updates([srv.update_for_message(C(TALK), mine, edit=True)], [C(TALK)]))
    wait_for(c, 'the edit', lambda: any(m['text'] == 'edited' for m in c.cmd('msgs').msgs()))
    srv.msgs[C(TALK)].remove(nested)
    srv.chpts[TALK] += 1
    srv.push_updates(srv.wrap_updates([{'_': 'updateDeleteChannelMessages', 'channel_id': TALK, 'messages': [nested['id']],
                                        'pts': srv.chpts[TALK], 'pts_count': 1}], [C(TALK)]))
    wait_for(c, 'the deletion', lambda: nested['id'] not in ids(c))
    t.eq(opened(c)['count'], '3', 'one less')
    # the group kept up while the thread was open
    tc.open_full(c, C(TALK))
    got = ids(c)
    t.check(chat['id'] in got and elsewhere['id'] in got and mine['id'] in got and nested['id'] not in got, 'group %r' % got)
    c.cmd('t open')
    c.cmd('older')
    srv.msgs[C(TALK)].remove(root)
    srv.chpts[TALK] += 1
    srv.push_updates(srv.wrap_updates([{'_': 'updateDeleteChannelMessages', 'channel_id': TALK, 'messages': [root['id']],
                                        'pts': srv.chpts[TALK], 'pts_count': 1}], [C(TALK)]))
    wait_for(c, 'the root deleted', lambda: root['id'] not in ids(c))
    d = opened(c)
    t.eq((d['rc'], d['root'], d['can_write']), ('1', '0', '0'), 'the thread ended')
    t.eq(c.cmd('send too late').rc('SEND'), -1, 'nothing sent')
    n = len(calls(srv, 'replies'))
    c.cmd('older')
    c.cmd('stale')
    c.cmd('sync')
    t.eq((len(calls(srv, 'replies')), mine['id'] in ids(c)), (n, True), 'no reload, what was loaded stays')


@scenario('send_reply_retry_restart')
def sc_send(t):
    srv = server(t)
    p, root, cm = post(srv, n=2)
    c = t.start()
    enter(c, p)
    t.eq(c.cmd('send my comment').rc('SEND'), 0, 'send')
    t.eq(calls(srv, 'send')[-1], ('send', C(TALK), root['id'], root['id']), 'into the thread')
    new = srv.msgs[C(TALK)][-1]['id']
    t.eq((ids(c)[-1], opened(c)['count'], info(c, C(NEWS), p['id'])[2]), (new, '3', 3), 'shown and counted once')
    local = int(c.cmd('begin an answer').kv('BEGIN')['local'])
    c.cmd('reply %d %d' % (local, cm[0]['id']))
    t.eq(c.cmd('perform %d' % local).rc('PERFORM'), 0, 'answer')
    t.eq(calls(srv, 'send')[-1], ('send', C(TALK), root['id'], cm[0]['id']), 'answering a comment')
    # a failed one stays with its thread
    srv.readonly[C(TALK)] = 'CHAT_WRITE_FORBIDDEN'
    t.eq(c.cmd('send lost').rc('SEND'), -8, 'refused')
    local = pend(c)[0]['local']
    t.eq(len(pend(c)), 1, 'failed, shown in the thread')
    tc.open_full(c, C(TALK))
    t.eq(pend(c), [], 'not in the group')
    plain = int(c.cmd('begin plain').kv('BEGIN')['local'])
    c.cmd('t open')
    c.cmd('older')
    t.eq([m['local'] for m in pend(c)], [local], 'and only its own in the thread')
    c.cmd('discard %d' % plain)
    c.close()
    del srv.readonly[C(TALK)]
    c2 = t.start(sync=False, more=False)
    c2.cmd('sync')
    t.eq(c2.cmd('perform %d' % local).rc('PERFORM'), 0, 'retried after a restart, no thread open')
    t.eq(calls(srv, 'send')[-1], ('send', C(TALK), root['id'], root['id']), 'still into the thread')
    tc.open_full(c2, C(NEWS))
    c2.cmd('sync')
    t.eq(info(c2, C(NEWS), p['id'])[2], 5, 'counted')


@scenario('isolation_draft_typing_poll_sched')
def sc_iso(t):
    srv = server(t)
    p, root, cm = post(srv, n=1)
    c = t.start()
    tc.open_full(c, C(TALK))
    c.cmd('setdraft channel %d 0 group words' % TALK)
    enter(c, p)
    t.eq(c.cmd('draft channel %d' % TALK).first('DRAFT'), 'DRAFT has=0', 'the thread does not show the group\'s draft')
    c.cmd('setdraft channel %d 0 comment words' % TALK)
    c.cmd('send a comment')
    c.cmd('t typing')
    t.eq(srv.typing_tops[-1], root['id'], 'typing in the thread')
    t.eq(c.cmd('s send channel %d 2000000000 later' % TALK).rc('S '), -50, 'no scheduling from a thread')
    tc.open_full(c, C(TALK))
    d = c.cmd('draft channel %d' % TALK).first('DRAFT')
    t.check(d.endswith('text=group words'), 'group draft untouched: %s' % d)
    c.cmd('t typing')
    t.eq(srv.typing_tops[-1], None, 'typing in the group')


@scenario('poll_voice_retry_after_close')
def sc_media(t):
    srv = server(t)
    p, root, cm = post(srv, n=1)
    c = t.start()
    enter(c, p)
    srv.media_errors = ['CHAT_SEND_POLL_FORBIDDEN']
    t.eq(c.cmd('pollnew 0 0 - q|a|b').rc('POLLNEW'), -8, 'refused')
    tc.open_full(c, C(TALK))
    t.eq(c.cmd('pollnew 0 1 - q|a|b').rc('POLLNEW'), 0, 'retried with the same random_id after closing')
    got = [x for x in srv.poll_calls if x[0] == 'new'][-1][3]
    t.eq((got or {}).get('top_msg_id'), root['id'], 'the poll still goes to the thread')
    t.eq(c.cmd('pollnew 0 0 - other|a|b').rc('POLLNEW'), 0, 'a new poll in the group')
    t.eq([x for x in srv.poll_calls if x[0] == 'new'][-1][3], None, 'no thread there')
    path = os.path.join(t.tmp, 'v.ogg')
    t.eq(c.cmd('vmake %s 1000' % path, timeout=120).rc('VMAKE'), 0, 'vmake')
    c.cmd('t open')
    c.cmd('older')
    r = c.cmd('vsend %s' % path)
    t.eq(calls(srv, 'send')[-1], ('send', C(TALK), root['id'], root['id']), 'a voice message into the thread: %r' % r.lines)


@scenario('read_and_read_updates')
def sc_read(t):
    srv = server(t)
    p, root, cm = post(srv, n=3)
    srv.thread_read[(TALK, root['id'])] = cm[0]['id']
    th.refresh(srv, TALK, root['id'])
    c = t.start()
    tc.open_full(c, C(NEWS))
    t.eq(info(c, C(NEWS), p['id'])[3], 1, 'unread comments')
    enter(c, p)
    n = len(srv.read_calls)
    t.eq(c.cmd('read').rc('READ'), 0, 'mark read in a thread')
    t.eq(calls(srv, 'read'), [('read', C(TALK), root['id'], cm[2]['id'])], 'readDiscussion')
    t.eq(len(srv.read_calls), n, 'never the group\'s read mark')
    t.eq((opened(c)['readmax'], info(c, C(NEWS), p['id'])[3]), (str(cm[2]['id']), 0), 'read')
    c.cmd('t read')
    t.eq(len(calls(srv, 'read')), 1, 'nothing new, nothing sent')
    c.cmd('send mine')
    mine = srv.msgs[C(TALK)][-1]['id']
    t.eq([m['read'] for m in c.cmd('msgs').msgs() if m['id'] == mine], [0], 'not read yet')
    srv.push_updates(srv.wrap_updates([{'_': 'updateReadChannelDiscussionOutbox', 'channel_id': TALK,
                                        'top_msg_id': root['id'], 'read_max_id': mine}], [C(TALK)]))
    wait_for(c, 'read by others', lambda: [m['read'] for m in c.cmd('msgs').msgs() if m['id'] == mine] == [1])
    later = th.add_comment(srv, TALK, root['id'], 'later', push=True)
    wait_for(c, 'a newer comment', lambda: later['id'] in ids(c))
    t.eq(info(c, C(NEWS), p['id'])[3], 1, 'unread again')
    srv.push_updates(srv.wrap_updates([{'_': 'updateReadChannelDiscussionInbox', 'channel_id': TALK, 'top_msg_id': root['id'],
                                        'read_max_id': later['id'], 'broadcast_id': NEWS, 'broadcast_post': p['id']}],
                                      [C(TALK)]))
    wait_for(c, 'read elsewhere', lambda: info(c, C(NEWS), p['id'])[3] == 0)
    t.eq(opened(c)['readmax'], str(later['id']), 'the open thread too')


@scenario('not_joined_poll_and_join')
def sc_guest(t):
    srv = server(t, left=True)
    p, root, cm = post(srv, n=2)
    del srv.dialogs[C(TALK)]                             # the real server lists no chat we are not in
    c = t.start()
    d = enter(c, p)
    t.eq((d['joined'], d['can_write'], d['must_join']), ('0', '1', '0'), 'comments without joining')
    t.eq(ids(c), [root['id']] + [m['id'] for m in cm], 'loaded')
    t.eq(c.cmd('send hello').rc('SEND'), 0, 'written without joining')
    mine = srv.msgs[C(TALK)][-1]['id']
    t.check('channel:%d' % TALK not in rows(c), 'no row in the chat list')
    new = th.add_comment(srv, TALK, root['id'], 'pushed to nobody')
    t.eq(c.cmd('t poll').rc('TPOLL'), 0, 'too early')
    n = len(calls(srv, 'replies'))
    time.sleep(10.3)
    t.eq(c.cmd('t poll').rc('TPOLL'), 1, 'something new')
    t.eq((ids(c)[-1], ids(c)[0], opened(c)['count']), (new['id'], root['id'], '4'), 'fetched')
    t.eq(c.cmd('t poll').rc('TPOLL'), 0, 'not again at once')
    t.eq(len(calls(srv, 'replies')), n + 1, 'one request')
    time.sleep(10.3)
    t.eq(c.cmd('t poll').rc('TPOLL'), 0, 'nothing new')
    t.check('channel:%d' % TALK not in rows(c), 'still no row')
    t.eq(c.cmd('t join').rc('TJOIN'), 0, 'join')
    t.eq(opened(c)['joined'], '1', 'a member')
    n = len(calls(srv, 'replies'))
    time.sleep(10.3)
    c.cmd('t poll')
    t.eq(len(calls(srv, 'replies')), n, 'members are not polled')
    t.check(mine in ids(c), 'own comment there')


@scenario('must_join_and_approval')
def sc_join(t):
    srv = server(t, left=True, join_to_send=True, join_request=True)
    p, root, cm = post(srv, n=1)
    c = t.start()
    d = enter(c, p)
    t.eq((d['joined'], d['can_write'], d['must_join']), ('0', '0', '1'), 'join first')
    t.eq(c.cmd('send no').rc('SEND'), -1, 'refused here')
    t.eq(c.cmd('t join').rc('TJOIN'), -80, 'approval needed')
    t.eq(opened(c)['joined'], '0', 'not a member')
    del srv.channels[TALK]['join_request']
    t.eq(c.cmd('t join').rc('TJOIN'), 0, 'join')
    d = opened(c)
    t.eq((d['joined'], d['can_write'], d['must_join']), ('1', '1', '0'), 'may write')
    t.eq(c.cmd('send yes').rc('SEND'), 0, 'sent')


@scenario('supergroup_replies')
def sc_reply_thread(t):
    srv = server(t)
    head = noise(srv, 'who comes?')
    r1 = noise(srv, 'me', extra={'reply_to': th.header(head['id'])})
    head['replies'] = th.replies_tl(srv, TALK, head['id'], post=False)
    c = t.start()
    tc.open_full(c, C(TALK))
    t.eq(info(c, C(TALK), head['id'])[:3], (1, 0, 1), 'replies of a group message')
    live = noise(srv, 'me too', extra={'reply_to': th.header(r1['id'], head['id'])}, push=True)
    wait_for(c, 'the reply', lambda: live['id'] in ids(c))
    t.eq(info(c, C(TALK), head['id'])[2], 2, 'counted')
    d = find(c, C(TALK), head['id'])
    t.eq((d['rc'], d['group'], int(d['root']), d['post']), ('0', 'channel:%d' % TALK, head['id'], 'channel:%d' % TALK), 'thread')
    c.cmd('t open')
    c.cmd('older')
    t.eq(ids(c), [head['id'], r1['id'], live['id']], 'the thread')


@scenario('counters_survive_restart')
def sc_snapshot(t):
    srv = server(t)
    p, root, cm = post(srv, n=3)
    c = t.start()
    enter(c, p)
    c.cmd('open channel %d' % NEWS)
    want = info(c, C(NEWS), p['id'])
    c.close()
    c2 = t.start(sync=False, more=False)
    c2.cmd('open channel %d' % NEWS)
    t.eq((info(c2, C(NEWS), p['id']), want[2]), (want, 3), 'from the snapshot')
    c2.cmd('open channel %d' % TALK)
    got = ids(c2)
    t.check(not got or cm[0]['id'] not in got, 'the thread was never saved as the group\'s history: %r' % got)


@scenario('hostile_answers')
def sc_hostile(t):
    srv = server(t)
    p, root, cm = post(srv, n=2)
    stray = noise(srv, 'stray')
    c = t.start()
    tc.open_full(c, C(NEWS))

    def bad(change, want, what):
        srv.find_mutate = change
        t.eq(find(c, C(NEWS), p['id'])['rc'], want, what)
        srv.find_mutate = None

    bad(lambda r: dict(r, messages=[]), '-1', 'no message')
    bad(lambda r: dict(r, messages=[{'_': 'messageEmpty', 'id': 5}]), '-1', 'deleted copy')
    bad(lambda r: dict(r, messages=[dict(srv.msgs[C(NEWS)][0])]), '-1', 'only the post itself')
    bad(lambda r: dict(r, chats=[]), '0', 'group already known')
    for err, rc in (('MSG_ID_INVALID', '-1'), ('CHANNEL_PRIVATE', '-8')):
        srv.find_error = err
        t.eq(find(c, C(NEWS), p['id'])['rc'], rc, err)
    srv.find_error = None
    find(c, C(NEWS), p['id'])
    c.cmd('t open')
    srv.replies_mutate = lambda r: dict(r, messages=r['messages'] + [stray, {'_': 'messageEmpty', 'id': 77}], count=-4)
    t.eq(c.cmd('older').rc('OLDER'), 0, 'foreign messages in the page')
    c.cmd('older')
    got = ids(c)
    t.check(stray['id'] not in got and got[0] == root['id'] and len(got) == 3, 'filtered: %r' % got)
    srv.replies_mutate = None
    srv.replies_error = 'CHANNEL_PRIVATE'
    c.cmd('stale')
    c.cmd('sync')
    t.eq(opened(c)['root'], '0', 'the group closed to us')
    n = len(calls(srv, 'replies'))
    for _ in range(3):
        c.cmd('older')
        c.cmd('sync')
        c.cmd('t poll')
    t.eq(len(calls(srv, 'replies')), n, 'no reload loop')
    srv.replies_error = None
    # a root that is gone when the thread is opened
    find(c, C(NEWS), p['id'])
    srv.msgs[C(TALK)].remove(root)
    c.cmd('t open')
    t.eq(c.cmd('older').rc('OLDER'), -8, 'clean error')
    n = len(calls(srv, 'replies'))
    c.cmd('older')
    c.cmd('older')
    t.eq(len(calls(srv, 'replies')), n, 'not asked again')


if __name__ == '__main__':
    sys.exit(tc.main())
