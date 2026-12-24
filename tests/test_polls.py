#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Polls end to end: core/tgl_chats.c and core/tgl_chats_poll.c through `build/tgl_login repl` and the fake server
(tests/chats_server.py + tests/polls_server.py). Usage: python3 tests/test_polls.py [-v] [-k substring]."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_chats as tc  # noqa: E402
import polls_server as ps  # noqa: E402
from test_chats import U, G, C  # noqa: E402

tc.SCENARIOS[:] = []
scenario = tc.scenario
ps.install()

CLOSED, PUBLIC, MULTIPLE, QUIZ = 1, 2, 4, 8


def server(t):
    srv = t.server()
    srv.polls, srv.poll_calls = {}, []
    srv.add_user(5000, 'Ann', 'A', 'ann')
    srv.add_user(5001, 'Bob', 'B', 'bob')
    srv.add_user(5002, 'Helper', None, 'helperbot', bot=True)
    srv.add_chat(700, 'Team', member_ids=[srv.me, 5000, 5001])
    return srv


def polls(c):
    """{msg id: {field: text}} of the open chat."""
    out = {}
    for line in c.cmd('polls').lines:
        if line.startswith('POLL id='):
            parts = line[5:].split('\t')
            d = dict(x.split('=', 1) for x in parts[0].split(' '))
            d.update(x.split('=', 1) for x in parts[1:])
            out[int(d['id'])] = d
    return out


def opts(c, mid):
    """[(voters, flags, percent)]"""
    return [tuple(int(x) for x in o.split(':')[-3:]) for o in polls(c)[mid]['opts'].split(';')]


@scenario('poll_shown_vote_retract')
def sc_vote(t):
    srv = server(t)
    m, st = ps.add_poll(srv, G(700), 'Lunch?', ['Pizza', 'Pasta', 'Rice'], votes={5000: [0], 5001: [1]},
                        msg_kw={'from_id': 5000})
    c = t.start()
    tc.open_full(c, G(700))
    p = polls(c)[m['id']]
    t.eq((p['q'], p['media'], p['total'], p['shows'], p['opts'].split(';')[0].split(':')[0]),
         ('Lunch?', 'Lunch?', '2', '0', 'Pizza'), 'parsed, results hidden before voting')
    t.eq(c.cmd('vote %d 0' % m['id']).rc('VOTE'), 0, 'vote')
    t.eq(srv.poll_calls[-1], ('vote', G(700), m['id'], [b'0']), 'the option sent')
    t.eq((opts(c, m['id']), polls(c)[m['id']]['total']), ([(2, 1, 67), (1, 0, 33), (0, 0, 0)], '3'), 'counted')
    t.eq(c.cmd('vote %d 1' % m['id']).rc('VOTE'), -1, 'one vote until retracted')
    srv.vote_error = 'OPTION_INVALID'
    t.eq(c.cmd('vote %d -' % m['id']).rc('VOTE'), -8, 'refused')
    t.eq(opts(c, m['id'])[0], (2, 1, 67), 'the choice is back')
    srv.vote_error = None
    c.cmd('votebegin %d -' % m['id'])
    t.eq(opts(c, m['id'])[0][:2], (1, 0), 'retracted at once')
    c.cmd('voteundo %d' % m['id'])
    t.eq(opts(c, m['id'])[0][:2], (2, 1), 'undone')
    t.eq(c.cmd('vote %d -' % m['id']).rc('VOTE'), 0, 'retract')
    t.eq((srv.poll_calls[-1][3], polls(c)[m['id']]['total']), ([], '2'), 'retracted')
    t.eq(c.cmd('vote %d 1' % m['id']).rc('VOTE'), 0, 'vote again')
    t.eq(c.cmd('vote %d 3' % m['id']).rc('VOTE'), -1, 'no such option')


@scenario('poll_live_min_and_restart')
def sc_live(t):
    srv = server(t)
    m, st = ps.add_poll(srv, G(700), 'Where?', ['Here', 'There'], msg_kw={'from_id': 5000})
    c = t.start()
    tc.open_full(c, G(700))
    c.cmd('vote %d 1' % m['id'])
    st['votes'][5000] = [b'1']
    st['votes'][5001] = [b'0']
    ps.push_update(srv, st, min_=True)                  # only the poll id and counts without our choice
    c.cmd('poll 300')
    t.eq((opts(c, m['id']), polls(c)[m['id']]['total']), ([(1, 0, 33), (2, 1, 67)], '3'), 'live, our choice kept')
    st['closed'] = True
    ps.push_update(srv, st, with_poll=True, with_peer=True)
    c.cmd('poll 300')
    t.eq(int(polls(c)[m['id']]['flags']) & CLOSED, CLOSED, 'closed live')
    t.eq(c.cmd('vote %d -' % m['id']).rc('VOTE'), -1, 'closed: nothing to do')
    before = polls(c)[m['id']]
    c.close()
    c2 = t.start(sync=False)
    c2.cmd('open group 700')
    t.eq(polls(c2).get(m['id']), before, 'kept in the snapshot')


@scenario('poll_edit_keeps_choice')
def sc_edit(t):
    srv = server(t)
    m, st = ps.add_poll(srv, U(5002), 'Q', ['a', 'b'])
    c = t.start()
    tc.open_full(c, U(5002))
    c.cmd('vote %d 0' % m['id'])
    st['closed'] = True
    ps.refresh_message(srv, st)
    m['media']['results'] = ps.results_tl(srv, st, min_=True)
    m['edit_date'] = srv.next_date()
    srv.pts += 1
    srv.push_updates(srv.wrap_updates([srv.update_for_message(U(5002), m, edit=True)], [U(5002)]))
    c.cmd('poll 300')
    t.eq((int(polls(c)[m['id']]['flags']) & CLOSED, opts(c, m['id'])[0][1]), (CLOSED, 1), 'closed by the edit, choice kept')


@scenario('poll_multiple_and_quiz')
def sc_multi(t):
    srv = server(t)
    a, _ = ps.add_poll(srv, G(700), 'Which?', ['x', 'y', 'z'], multiple_choice=True, votes={5000: [0, 1]},
                       msg_kw={'from_id': 5000})
    q, _ = ps.add_poll(srv, G(700), '2+2?', ['3', '4'], quiz=True, correct=[1], solution='Count again.',
                       msg_kw={'from_id': 5000})
    c = t.start()
    tc.open_full(c, G(700))
    t.eq(c.cmd('vote %d 0,2' % a['id']).rc('VOTE'), 0, 'two ticks')
    t.eq(srv.poll_calls[-1][3], [b'0', b'2'], 'both sent')
    t.eq(opts(c, a['id']), [(2, 1, 100), (1, 0, 50), (1, 1, 50)], 'percent of voters')
    t.eq(polls(c)[q['id']]['sol'], '', 'no explanation before answering')
    t.eq(c.cmd('vote %d 0' % q['id']).rc('VOTE'), 0, 'wrong answer')
    t.eq((opts(c, q['id']), polls(c)[q['id']]['sol']), ([(1, 1, 100), (0, 2, 0)], 'Count again.'), 'marked, explained')
    t.eq(c.cmd('vote %d -' % q['id']).rc('VOTE'), -1, 'a quiz answer stays')


@scenario('poll_refresh_sparingly')
def sc_refresh(t):
    srv = server(t)
    m, st = ps.add_poll(srv, G(700), 'Old?', ['a', 'b'], msg_kw={'from_id': 5000})
    c = t.start()
    tc.open_full(c, G(700))
    st['votes'][5000] = [b'0']
    st['closed'] = True
    t.eq(c.cmd('pollrefresh').first('POLLREFRESH'), 'POLLREFRESH v=1', 'asked')
    t.eq((opts(c, m['id'])[0][0], polls(c)[m['id']]['shows']), (1, '1'), 'fresh results')
    t.eq(c.cmd('pollrefresh').first('POLLREFRESH'), 'POLLREFRESH v=0', 'not again')
    t.eq(len([x for x in srv.poll_calls if x[0] == 'results']), 1, 'one request')
    tc.open_full(c, U(5000))
    t.eq(c.cmd('pollrefresh').first('POLLREFRESH'), 'POLLREFRESH v=0', 'no poll there')


@scenario('poll_voters_paged')
def sc_voters(t):
    srv = server(t)
    srv.votes_page = 1
    m, _ = ps.add_poll(srv, G(700), 'Who?', ['a', 'b'], public_voters=True, votes={5000: [0], 5001: [0]},
                       msg_kw={'from_id': 5000})
    n, _ = ps.add_poll(srv, G(700), 'Secret', ['a', 'b'], msg_kw={'from_id': 5000})
    c = t.start()
    tc.open_full(c, G(700))
    r = c.cmd('pollvoters %d 0' % m['id'])
    t.eq((r.first('VOTERS'), r.first('VOTER ')), ('VOTERS rc=0 n=1 total=2 next=1', 'VOTER id=5000'), 'first page')
    r = c.cmd('pollvoters %d 0 1' % m['id'])
    t.eq((r.first('VOTERS'), r.first('VOTER ')), ('VOTERS rc=0 n=1 total=2 next=', 'VOTER id=5001'), 'second page')
    t.eq(c.cmd('pollvoters %d 0' % n['id']).rc('VOTERS'), -1, 'anonymous: not asked')
    t.eq(c.cmd('pollvoters %d 5' % m['id']).rc('VOTERS'), -1, 'no such option')


@scenario('poll_create_reply_stop')
def sc_create(t):
    srv = server(t)
    first = srv.add_message(G(700), 'hi', push=False, from_id=5000)
    srv.add_channel(800, 'News', broadcast=True)
    srv.add_message(C(800), 'post', push=False)
    srv.add_channel(801, 'Mine', broadcast=True, creator=True)
    srv.add_message(C(801), 'post', push=False)
    srv.add_channel(802, 'No polls', megagroup=True, default_banned={'send_polls': True})
    srv.add_message(C(802), 'm', push=False, from_id=5000)
    srv.add_message(U(5000), 'm', push=False)
    srv.add_message(U(5002), 'm', push=False)
    c = t.start()
    for key, can in ((C(800), 0), (C(801), 1), (C(802), 0), (U(5000), 0), (U(5002), 1), (G(700), 1)):
        tc.open_full(c, key)
        t.eq(c.cmd('polls').first('POLLS'), 'POLLS canpolls=%d' % can, 'can create in %s' % (key,))
    tc.open_full(c, C(802))
    t.eq(c.cmd('pollnew 0 0 - q|a|b').rc('POLLNEW'), -50, 'banned: not sent')
    tc.open_full(c, C(801))
    t.eq(c.cmd('pollnew 0 0 p q|a|b').rc('POLLNEW'), -1, 'no public voters in a channel')
    tc.open_full(c, G(700))
    n0 = len(srv.poll_calls)
    for bad in ('q|a', 'q|a| ', ' |a|b', 'q|' + 'x' * 101 + '|b', 'x' * 256 + '|a|b', 'q|1|2|3|4|5|6|7|8|9|10|11'):
        t.eq(c.cmd('pollnew 0 0 - %s' % bad).rc('POLLNEW'), -1, 'refused: %s' % bad[:30])
    t.eq(len(srv.poll_calls), n0, 'nothing sent')
    srv.media_errors = ['CHAT_SEND_POLL_FORBIDDEN']
    t.eq(c.cmd('pollnew %d 0 pq1 Capital of Italy?|Milan| Rome |=Always Rome' % first['id']).rc('POLLNEW'), -8, 'refused')
    t.eq(c.cmd('pollnew %d 1 pq1 Capital of Italy?|Milan| Rome |=Always Rome' % first['id']).rc('POLLNEW'), 0, 'created')
    t.eq(srv.sent_random_ids[-1], srv.sent_random_ids[-2], 'the retry has the same random_id')
    media = srv.poll_calls[-1][2]
    t.eq((media['correct_answers'], media['poll'].get('public_voters'), media['poll'].get('quiz'),
          srv.poll_calls[-1][3]['reply_to_msg_id']), ([1], True, True, first['id']), 'what was sent')
    new = srv.msgs[G(700)][-1]['id']
    p = polls(c)[new]
    t.eq((p['q'], p['opts'].split(';')[1].split(':')[0]), ('Capital of Italy?', 'Rome'), 'shown, trimmed')
    t.eq(c.cmd('pollnew 0 1 pq1 Capital of Italy?|Milan|Rome').rc('POLLNEW'), 0, 'sent twice is once')
    t.eq(len([m for m in srv.msgs[G(700)] if m.get('media')]), 1, 'one poll on the server')
    t.eq(c.cmd('pollnew 0 0 m Which?|a|b|c').rc('POLLNEW'), 0, 'anonymous, several answers')
    t.check(not srv.poll_calls[-1][2]['poll'].get('public_voters'), 'anonymous')
    t.eq(c.cmd('pollstop %d' % first['id']).rc('POLLSTOP'), -1, 'not a poll')
    t.eq(c.cmd('pollstop %d' % new).rc('POLLSTOP'), 0, 'stop')
    t.eq(int(polls(c)[new]['flags']) & (CLOSED | QUIZ | PUBLIC), CLOSED | QUIZ | PUBLIC, 'closed')
    t.eq(c.cmd('pollstop %d' % new).rc('POLLSTOP'), -1, 'already closed')


if __name__ == '__main__':
    sys.exit(tc.main())
