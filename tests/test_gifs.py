#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Sending GIFs end to end: core/tgl_gifs.c and tgl_chats_gifs.inc through `build/tgl_login repl` and the fake server
(tests/chats_server.py + tests/gifs_server.py). Usage: python3 tests/test_gifs.py [-v] [-k substring]."""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_chats as tc  # noqa: E402
import threads_server as th  # noqa: E402
import gifs_server as gs  # noqa: E402
from test_chats import U, C  # noqa: E402

tc.SCENARIOS[:] = []
scenario = tc.scenario
th.install()
gs.install()

ANN, TALK, NEWS = U(5000), 900, 800
JPEG = None


def setup(t, key=ANN, env=None, before=None, **group):
    srv = t.server()
    th.setup(srv)
    gs.setup(srv)
    srv.add_user(5000, 'Ann', 'A', 'ann')
    srv.add_channel(TALK, 'Talk', megagroup=True, **group)
    srv.add_message(C(TALK), 'start', from_id=5000, push=False)
    srv.add_message(ANN, 'hi', push=False)
    if before:
        before(srv)
    c = t.start(env=env)
    tc.open_full(c, key)
    return srv, c


def gf(c, line, rc=0):
    r = c.cmd('gf ' + line)
    if rc is not None:
        c.t.eq(r.rc('GF rc='), rc, 'gf %s: %s' % (line, r.lines))
    return r


def listing(c):
    r = gf(c, 'list')
    head = r.kv('GFLIST ')
    head['s'] = [int(x['id']) for x in r.rows(r.lines, 'GFSAVED')]
    head['r'] = [int(x['id']) for x in r.rows(r.lines, 'GFRESULT')]
    return head


def query(c, key, text):
    return int(gf(c, 'query %s %d %s' % (tc.cli_type(key), key[1], text)).kv('GFQUERY ')['gen'])


def local(r):
    return int(re.search(r'local=(-?\d+)', r.first('GFSEND')).group(1))


def calls(srv, kind):
    return [x for x in srv.gif_calls if x[0] == kind]


def outgoing(srv, key):
    return [m for m in srv.msgs[key] if m.get('out')]


def gifs(srv, n):
    return [gs.new_gif(srv) for _ in range(n)]


@scenario('saved_list_and_hash')
def sc_saved(t):
    srv, c = setup(t)
    srv.saved = gifs(srv, 3)
    srv.saved.append(srv.add_video())                 # not an animation: skipped
    gf(c, 'load')
    d = listing(c)
    t.eq((d['loaded'], d['stale'], d['s']), ('1', '0', [x['id'] for x in srv.saved[:3]]), 'the saved list')
    gf(c, 'load')
    t.eq(len(calls(srv, 'saved')), 1, 'fresh: not asked again')
    srv.queue = None
    srv.push_updates(srv.wrap_updates([{'_': 'updateSavedGifs'}], []))
    c.cmd('poll 300')
    t.eq(listing(c)['stale'], '1', 'updateSavedGifs marks it stale')
    gf(c, 'load')
    t.check(calls(srv, 'saved')[-1][1] != 0, 'the hash is sent: %r' % calls(srv, 'saved'))
    d = listing(c)
    t.eq((d['stale'], len(d['s'])), ('0', 3), 'not modified keeps the list')
    srv.saved = gifs(srv, 250)
    srv.push_updates(srv.wrap_updates([{'_': 'updateSavedGifs'}], []))
    c.cmd('poll 300')
    gf(c, 'load')
    t.eq(len(listing(c)['s']), 200, 'bounded')
    t.eq(srv.violations, [], 'violations')


@scenario('save_and_remove')
def sc_save(t):
    made = {}

    def before(srv):
        made['a'], made['b'] = gifs(srv, 2)
        made['m'] = srv.add_gif_message(ANN, made['b'], push=False, from_id=5000)
    srv, c = setup(t, before=before)
    a, b, msg = made['a'], made['b'], made['m']
    srv.saved = [a]
    gf(c, 'load')
    idx = [r['idx'] for r in tc.msg_rows(c) if r['id'] == msg['id']][0]
    t.eq(gf(c, 'msg %d' % idx).kv('GFMSG ')['savable'], '1', 'a GIF message can be saved')
    gf(c, 'msgsave %d' % idx)
    t.eq(calls(srv, 'save')[-1], ('save', b['id'], False), 'saveGif')
    t.eq(listing(c)['s'], [b['id'], a['id']], 'it is in front at once, the list is stale')
    t.eq(listing(c)['stale'], '1', 'and read again next time')
    gf(c, 'unsave %d' % a['id'])
    t.eq(calls(srv, 'save')[-1], ('save', a['id'], True), 'removed')
    t.eq(listing(c)['s'], [b['id']], 'gone from the list')
    gf(c, 'unsave 12345', rc=-1)
    # an expired file reference of the message: read again, saved on the second try
    b['ref'] = os.urandom(24)
    for m in b['msgs']:
        m['media']['document']['file_reference'] = b['ref']
    n = len(calls(srv, 'save'))
    gf(c, 'msgsave %d' % idx)
    t.eq(len(calls(srv, 'save')), n + 1, 'saved with the new reference')
    # ... and of a GIF of the saved list
    b['ref'] = os.urandom(24)
    gf(c, 'unsave %d' % b['id'])
    t.eq(listing(c)['s'], [], 'removed after the refresh')
    t.eq(srv.violations, [], 'violations')


@scenario('not_savable')
def sc_protected(t):
    made = {}

    def before(srv):
        made['m'] = srv.add_gif_message(C(TALK), gifs(srv, 1)[0], push=False, from_id=5000)
    srv, c = setup(t, key=C(TALK), noforwards=True, before=before)
    m = made['m']
    idx = [r['idx'] for r in tc.msg_rows(c) if r['id'] == m['id']][0]
    t.eq(gf(c, 'msg %d' % idx).kv('GFMSG ')['savable'], '0', 'protected content')
    gf(c, 'msgsave %d' % idx, rc=-50)
    t.eq(calls(srv, 'save'), [], 'nothing sent')


@scenario('search_pages')
def sc_search(t):
    srv, c = setup(t)
    docs = gifs(srv, 7)
    srv.results['cat'] = docs[:2] + [gs.web_result('w1'), docs[2], docs[0]] + docs[3:]
    g = query(c, ANN, 'cat')
    gf(c, 'search %d' % g)
    d = listing(c)
    t.eq((d['searched'], d['complete'], d['r']), ('1', '0', [docs[0]['id'], docs[1]['id']]), 'web results are skipped')
    t.eq(calls(srv, 'search')[-1], ('search', ANN, 'cat', ''), 'the open chat is the peer')
    gf(c, 'search %d' % g)
    t.eq(len(calls(srv, 'search')), 1, 'the first page is there')
    gf(c, 'more %d' % g)
    t.eq(listing(c)['r'], [x['id'] for x in docs[:4]], 'second page, without the repeated one')
    gf(c, 'more %d' % g)
    gf(c, 'more %d' % g)
    d = listing(c)
    t.eq((d['r'], d['complete']), ([x['id'] for x in docs], '1'), 'all pages')
    n = len(calls(srv, 'search'))
    gf(c, 'more %d' % g)
    t.eq(len(calls(srv, 'search')), n, 'nothing after the end')
    t.eq(len(calls(srv, 'resolve')), 1, 'the bot is resolved once')
    t.eq(query(c, ANN, ' cat '), g, 'the same query keeps its results while cache_time lasts')
    # a late search of an old query asks nothing
    g2 = query(c, ANN, 'dog')
    t.check(g2 != g, 'new number')
    gf(c, 'search %d' % g)
    gf(c, 'more %d' % g)
    t.eq((len(calls(srv, 'search')), listing(c)['r']), (n, []), 'the old query is dropped')
    gf(c, 'search %d' % g2)
    d = listing(c)
    t.eq((d['r'], d['searched'], d['complete']), ([], '1', '1'), 'no results')
    g3 = query(c, ANN, 'x')
    gf(c, 'search %d' % g3)
    t.eq(len(calls(srv, 'search')), n + 1, 'a single letter is not searched')
    srv.cache_time = 0
    g4 = query(c, ANN, 'cat')
    gf(c, 'search %d' % g4)
    t.check(query(c, ANN, 'cat') != g4, 'cache_time 0: searched again')
    t.eq(len(calls(srv, 'resolve')), 1, 'still once')
    t.eq(srv.violations, [], 'violations')


@scenario('search_bounded')
def sc_bounded(t):
    srv, c = setup(t)
    srv.page_size = 50
    srv.results['many'] = gifs(srv, 200)
    g = query(c, ANN, 'many')
    gf(c, 'search %d' % g)
    t.eq(len(listing(c)['r']), 24, 'a page is bounded')
    for _ in range(8):
        gf(c, 'more %d' % g)
    d = listing(c)
    t.eq((len(d['r']), d['complete']), (96, '1'), 'all pages of 200 results, 24 each')


@scenario('hostile_answers')
def sc_hostile(t):
    srv, c = setup(t)
    good = gifs(srv, 1)[0]
    plain = srv.add_video()
    big = gs.new_gif(srv, announced_size=1 << 30)

    def answer(results, next_offset=None, cache=-5):
        o = {'_': 'messages.botResults', 'query_id': 1, 'results': results, 'cache_time': cache, 'users': []}
        if next_offset is not None:
            o['next_offset'] = next_offset
        return o
    nodoc = {'_': 'botInlineMediaResult', 'id': 'n', 'type': 'gif', 'send_message': {'_': 'botInlineMessageMediaAuto', 'message': ''}}
    srv.search_mutate = lambda q, o: answer(
        [nodoc, gs.result(srv, 'x' * 200, good), gs.result(srv, '', good), gs.result(srv, 'p', plain), gs.result(srv, 'b', big),
         gs.result(srv, 'ok', good)], next_offset='y' * 500)
    g = query(c, ANN, 'bad')
    gf(c, 'search %d' % g)
    d = listing(c)
    t.eq((d['r'], d['complete']), ([good['id']], '1'), 'only the good one, an absurd offset ends the list')
    srv.search_mutate = lambda q, o: answer([], next_offset='1')
    g = query(c, ANN, 'empty')
    gf(c, 'search %d' % g)
    t.eq(listing(c)['complete'], '1', 'an empty page does not keep us asking')
    srv.search_mutate = None
    srv.search_error = 'BOT_RESPONSE_TIMEOUT'
    g = query(c, ANN, 'err')
    gf(c, 'search %d' % g, rc=-8)
    t.eq(listing(c)['searched'], '0', 'an error is not an empty result')
    srv.search_error = None
    gf(c, 'search %d' % g)
    srv.saved_mutate = lambda: {'_': 'messages.savedGifs', 'hash': 0, 'gifs': [srv.doc_tl(srv.add_voice())]}
    gf(c, 'load')
    t.eq(listing(c)['s'], [], 'not GIFs')


@scenario('bot_missing_or_not_a_bot')
def sc_bot(t):
    srv, c = setup(t)
    srv.users[gs.BOT].pop('bot')
    g = query(c, ANN, 'cat')
    gf(c, 'search %d' % g, rc=-90)
    gf(c, 'search %d' % g, rc=-90)
    t.eq((len(calls(srv, 'resolve')), len(calls(srv, 'search'))), (1, 0), 'not a bot: asked once, nothing sent to it')


@scenario('bot_not_found')
def sc_bot2(t):
    srv, c = setup(t)
    srv.bot_missing = True
    g = query(c, ANN, 'cat')
    gf(c, 'search %d' % g, rc=-90)
    t.eq(calls(srv, 'search'), [], 'nothing searched')


@scenario('bot_name_absent_in_config')
def sc_noname(t):
    srv = t.server(cfg_over={'gif_search_username': None})
    th.setup(srv)
    gs.setup(srv)
    srv.add_user(5000, 'Ann', 'A', 'ann')
    srv.add_message(ANN, 'hi', push=False)
    srv.results['cat'] = gifs(srv, 1)
    c = t.start()
    tc.open_full(c, ANN)
    g = query(c, ANN, 'cat')
    gf(c, 'search %d' % g)
    d = listing(c)
    t.eq((d['bot'], len(d['r'])), ('gif', 1), '"gif" when the server names none')


@scenario('send_saved_reply_silent_thumb')
def sc_send(t):
    srv, c = setup(t)
    jpeg = tc.jpeg_fixture() if hasattr(tc, 'jpeg_fixture') else b'\xff\xd8' + os.urandom(500) + b'\xff\xd9'
    a = gs.new_gif(srv, thumb=jpeg)
    srv.saved = [a, gs.new_gif(srv)]
    gf(c, 'load')
    r = gf(c, 'send saved %d' % a['id'])
    s = srv.gif_sends[-1]
    t.eq((s[0], s[1], s[3], s[4]), ('media', ANN, a['id'], False), 'sendMedia with the document')
    t.eq(len(outgoing(srv, ANN)), 1, 'delivered')
    rows = tc.msg_rows(c)
    t.check(rows[-1]['kind'] == rows[-1]['kind'] and rows[-1]['state'] == 0 and rows[-1]['local'] == local(r), 'sent: %r' % rows[-1])
    m = gf(c, 'msg %d' % rows[-1]['idx']).kv('GFMSG ')
    t.eq((m['gif'], m['savable'], int(m['gifid'])), ('1', '1', a['id']), 'a GIF message')
    t.eq(listing(c)['s'][0], a['id'], 'the list is only changed by the server')
    target = srv.msgs[ANN][0]['id']
    gf(c, 'silent')
    gf(c, 'send saved %d %d' % (a['id'], target))
    s = srv.gif_sends[-1]
    t.eq((s[4], srv.reply_log[-1]), (True, (ANN, target)), 'silent reply')
    r = gf(c, 'begin saved %d' % a['id'])
    m = gf(c, 'msg %d' % tc.msg_rows(c)[-1]['idx']).kv('GFMSG ')
    t.eq((m['id'], m['gif'], m['state'], m['savable']), ('0', '1', '1', '0'), 'pending')
    t.check(int(m['thumb']) > 0, 'with the inline thumbnail')
    t.eq(c.cmd('discard %d' % local(r)).rc('DISCARD'), 0, 'discard')
    path = os.path.join(t.tmp, 'thumb')
    gf(c, 'dl %d %s' % (a['id'], path))
    t.eq(open(path, 'rb').read() if os.path.exists(path) else b'', jpeg, 'only the thumbnail is downloaded')
    gf(c, 'send saved 999', rc=-1)
    t.eq(srv.violations, [], 'violations')


@scenario('send_lost_answer_same_random_id')
def sc_lost(t):
    srv, c = setup(t, env={'TGL_CHATS_TIMEOUT_MS': '1500'})
    a = gs.new_gif(srv)
    srv.saved = [a]
    srv.results['cat'] = [gs.new_gif(srv)]
    gf(c, 'load')
    g = query(c, ANN, 'cat')
    gf(c, 'search %d' % g)
    for method, line in (('messages.sendMedia', 'send saved %d' % a['id']),
                         ('messages.sendInlineBotResult', 'send results %d' % srv.results['cat'][0]['id'])):
        n = len(outgoing(srv, ANN))
        srv.add_fault(method, ('x',), stage='chat')
        srv.faults[-1].action = ('deliver_silent',)
        r = gf(c, line, rc=None)
        t.check(r.rc('GF rc=') in (-5, -4), 'timeout %s' % r.lines)
        c.cmd('perform %d' % local(r))
        t.eq(len(set(x[2] for x in srv.gif_sends[-2:])), 1, 'the same random_id')
        t.eq(len(outgoing(srv, ANN)), n + 1, 'sent once')


@scenario('send_result_and_expired_query')
def sc_inline(t):
    srv, c = setup(t)
    docs = gifs(srv, 4)
    srv.results['cat'] = docs
    g = query(c, ANN, 'cat')
    gf(c, 'search %d' % g)
    gf(c, 'more %d' % g)
    gf(c, 'send results %d' % docs[0]['id'])
    s = srv.gif_sends[-1]
    t.eq((s[0], s[3], s[4], s[5]), ('inline', 1001, 'r0_0', True), 'sendInlineBotResult, the query of its page, via hidden')
    gf(c, 'send results %d' % docs[3]['id'])
    t.eq(srv.gif_sends[-1][3:5], (1002, 'r3_0'), 'the second page has its own query id')
    for err in ('QUERY_ID_INVALID', 'RESULT_ID_INVALID'):
        n, sent = len(srv.gif_sends), len(outgoing(srv, ANN))
        srv.inline_errors = [err]
        gf(c, 'send results %d' % docs[1]['id'])
        a, b = srv.gif_sends[n:]
        t.eq((a[0], b[0], a[2] == b[2], b[3]), ('inline', 'media', True, docs[1]['id']), 'fallback to the document: ' + err)
        t.eq(len(outgoing(srv, ANN)), sent + 1, 'sent once')
    # an expired reference on top: refreshed from the page it came with, once
    docs[2]['ref'] = os.urandom(24)
    n = len(srv.gif_sends)
    srv.inline_errors = ['QUERY_ID_INVALID']
    gf(c, 'send results %d' % docs[2]['id'])
    t.eq([x[0] for x in srv.gif_sends[n:]], ['inline', 'media', 'media'], 'fallback, refresh, again')
    t.eq(len(set(x[2] for x in srv.gif_sends[n:])), 1, 'one random_id')
    t.eq(calls(srv, 'search')[-1][3], '', 'the page was read again')
    # any other error is shown, not worked around
    n = len(srv.gif_sends)
    srv.inline_errors = ['CHAT_WRITE_FORBIDDEN']
    gf(c, 'send results %d' % docs[0]['id'], rc=-8)
    t.eq(len(srv.gif_sends), n + 1, 'no second try')
    t.eq(srv.violations, [], 'violations')


@scenario('saved_file_reference_refresh')
def sc_ref(t):
    srv, c = setup(t)
    a = gs.new_gif(srv)
    srv.saved = [a]
    gf(c, 'load')
    a['ref'] = os.urandom(24)
    gf(c, 'send saved %d' % a['id'])
    t.eq([x[0] for x in srv.gif_sends], ['media', 'media'], 'sent again')
    t.eq(srv.gif_sends[0][2], srv.gif_sends[1][2], 'the same random_id')
    t.eq(calls(srv, 'saved')[-1][1], 0, 'the list read whole')
    a['ref'] = os.urandom(24)
    srv.media_errors = ['FILE_REFERENCE_EXPIRED', 'FILE_REFERENCE_EXPIRED']
    gf(c, 'send saved %d' % a['id'], rc=-8)
    t.eq(len(srv.gif_sends), 4, 'only one retry')


@scenario('comment_thread')
def sc_thread(t):
    srv = t.server()
    th.setup(srv)
    gs.setup(srv)
    srv.add_channel(NEWS, 'News', broadcast=True)
    srv.add_channel(TALK, 'Talk', megagroup=True)
    p, root = th.add_post(srv, NEWS, TALK, 'post')
    cm = th.add_comment(srv, TALK, root['id'], 'first')
    a, b = gifs(srv, 2)
    srv.saved, srv.results['cat'] = [a], [b]
    c = t.start()
    tc.open_full(c, C(NEWS))
    c.cmd('t find channel %d %d' % (NEWS, p['id']))
    c.cmd('t open')
    c.cmd('older')
    gf(c, 'load')
    gf(c, 'send saved %d' % a['id'])
    t.eq((srv.gif_sends[-1][5]['reply_to_msg_id'], srv.gif_sends[-1][5].get('top_msg_id')), (root['id'], root['id']), 'into the thread')
    g = query(c, C(TALK), 'cat')
    gf(c, 'search %d' % g)
    gf(c, 'send results %d %d' % (b['id'], cm['id']))
    r = srv.gif_sends[-1][7]
    t.eq((r['reply_to_msg_id'], r['top_msg_id']), (cm['id'], root['id']), 'an answer to a comment')
    t.eq(len([m for m in tc.msg_rows(c) if m['state'] == 0 and m['gif'] == 1]), 2, 'both shown in the thread')
    t.eq(srv.violations, [], 'violations')


@scenario('forbidden_chat')
def sc_forbidden(t):
    srv, c = setup(t, key=C(TALK), default_banned={'send_gifs': True})
    a = gs.new_gif(srv)
    srv.saved = [a]
    gf(c, 'load')
    t.eq(gf(c, 'caps channel %d' % TALK).kv('GFCAPS ')['gifs'], '0', 'not offered')
    gf(c, 'send saved %d' % a['id'], rc=-50)
    t.eq(srv.gif_sends, [], 'nothing sent')
    t.eq(gf(c, 'caps user 5000').kv('GFCAPS ')['gifs'], '1', 'allowed in a private chat')


if __name__ == '__main__':
    sys.exit(tc.main())
