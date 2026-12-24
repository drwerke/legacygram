#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""End-to-end tests of bot buttons and keyboards (core/tgl_markup.c, core/tgl_chats_bots.c) through `build/tgl_login repl`
and the fake server (tests/bots_server.py). Usage: python3 tests/test_bots.py [-v] [-k substring]."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_chats as tc  # noqa: E402
import bots_server  # noqa: E402,F401
from test_chats import U, G, Res  # noqa: E402

tc.SCENARIOS[:] = []
scenario = tc.scenario
BOT = 5000


def inline(*rows):
    return {'_': 'replyInlineMarkup', 'rows': [{'_': 'keyboardInlineButtonRow', 'buttons': [
        {'_': 'keyboardInlineButton', 'text': t, 'type': a} for t, a in r]} for r in rows]}


def cb(data):
    return {'_': 'inlineButtonTypeCallback', 'data': data}


def keyboard(*rows, **flags):
    k = {'_': 'replyKeyboardMarkup', 'rows': [{'_': 'keyboardButtonRow', 'buttons': [
        {'_': 'keyboardButton', 'text': t, 'type': {'_': a}} for t, a in r]} for r in rows]}
    k.update(flags)
    return k


def setup(t):
    srv = t.server()
    srv.add_user(BOT, 'Helper', None, 'helper_bot', bot=True)
    srv.bot_info = {BOT: [('start', 'Begin'), ('help', 'What I can do'), ('bad one', 'dropped')]}
    return srv


def b(c, line):
    return c.cmd('b ' + line)


def markup(c, mid):
    r = b(c, 'markup %d' % mid)
    return r.kv('MARKUP '), Res.rows(r.lines, 'BUTTON')


@scenario('inline_buttons_edit_and_restart')
def sc_inline(t):
    srv = setup(t)
    k = U(BOT)
    m = srv.add_message(k, 'pick', push=False, extra={'reply_markup': inline(
        [('Yes', cb(b'y')), ('No', cb(b'n'))],
        [('Site', {'_': 'inlineButtonTypeUrl', 'url': 'https://example.com/a'}),
         ('Copy', {'_': 'inlineButtonTypeCopy', 'copy_text': 'code 42'}),
         ('Game', {'_': 'inlineButtonTypeGame'}),
         ('Pw', {'_': 'inlineButtonTypeCallback', 'requires_password': True, 'data': b'p'})],
        [('Share', {'_': 'inlineButtonTypeSwitchInline', 'same_peer': True, 'query': 'cats'}),
         ('Long', cb(b'z' * 65))])})
    c = t.start()
    c.cmd('open user %d' % BOT)
    c.cmd('older')
    kv, bt = markup(c, m['id'])
    t.eq((kv['kind'], kv['rows'], kv['bot']), ('1', '3', str(BOT)), 'inline markup of the bot')
    t.eq([(x['row'], x['col'], x['type'], x['text']) for x in bt],
         [(0, 0, 2, 'Yes'), (0, 1, 2, 'No'), (1, 0, 3, 'Site'), (1, 1, 5, 'Copy'), (1, 2, 10, 'Game'), (1, 3, 10, 'Pw'),
          (2, 0, 6, 'Share'), (2, 1, 10, 'Long')], 'types and places')
    t.eq((bt[2]['data'], bt[3]['data'], bt[6]['data'], bt[6]['flags']), ('https://example.com/a', 'code 42', 'cats', 1), 'data')
    # the bot replaces its buttons by editing
    for x in srv.msgs[k]:
        x['reply_markup'] = inline([('Done', cb(b'd'))])
    srv.edit_message(k, m['id'], 'picked')
    c.cmd('poll 500')
    kv, bt = markup(c, m['id'])
    t.eq([x['text'] for x in bt], ['Done'], 'edited buttons')
    c.close()
    c = t.attach(port=1, env={'TGL_CHATS_TIMEOUT_MS': '1500'})
    c.cmd('open user %d' % BOT)
    c.cmd('older')
    kv, bt = markup(c, m['id'])
    t.eq([(x['text'], x['data']) for x in bt], [('Done', 'd')], 'kept in the snapshot')
    c.close()
    c = t.attach()
    c.cmd('sync')
    c.cmd('open user %d' % BOT)
    c.cmd('older')
    srv.msgs[k][-1].pop('reply_markup')
    srv.edit_message(k, m['id'], 'gone')
    c.cmd('poll 500')
    t.eq(markup(c, m['id'])[0]['kind'], '0', 'an edit without markup removes the buttons')


@scenario('callback_answers')
def sc_callback(t):
    srv = setup(t)
    k = U(BOT)
    m = srv.add_message(k, 'pick', push=False, extra={'reply_markup': inline(
        [('a', cb(b'a')), ('slow', cb(b'slow')), ('open', cb(b'open')), ('stale', cb(b'stale')),
         ('u', {'_': 'inlineButtonTypeUrl', 'url': 'https://example.com'})])})
    srv.callbacks = {b'a': {'alert': True, 'message': 'Well done'}, b'slow': 'BOT_RESPONSE_TIMEOUT',
                     b'open': {'has_url': True, 'url': 'https://t.me/helper_bot?start=1'}, b'stale': 'MESSAGE_ID_INVALID'}
    c = t.start()
    c.cmd('open user %d' % BOT)
    c.cmd('older')
    r = b(c, 'cb %d 0 0' % m['id'])
    t.eq(r.kv('CB '), {'rc': '0', 'timeout': '0', 'alert': '1'}, 'answered')
    t.check('message=Well done' in r.first('CB '), 'the text')
    t.eq(b(c, 'cb %d 0 1' % m['id']).kv('CB '), {'rc': '0', 'timeout': '1', 'alert': '0'}, 'a slow bot is not an error')
    t.check('url=https://t.me/helper_bot?start=1' in b(c, 'cb %d 0 2' % m['id']).first('CB '), 'an address')
    t.eq(b(c, 'cb %d 0 3' % m['id']).rc('CB'), -8, 'other errors are reported')
    n = len(srv.bcalls)
    t.eq(b(c, 'cb %d 0 4' % m['id']).rc('CB'), -1, 'not a callback button')
    t.eq(b(c, 'cb %d 3 0' % m['id']).rc('CB'), -1, 'no such button')
    t.eq(len(srv.bcalls), n, 'nothing sent for those')
    t.eq(srv.bcalls[0], ('callback', k, m['id'], b'a'), 'the data of the button')


@scenario('reply_keyboard_states')
def sc_keyboard(t):
    srv = setup(t)
    k = U(BOT)
    srv.add_chat(700, 'Team', member_ids=[srv.me, BOT])
    g = G(700)
    m = srv.add_message(k, 'menu', push=False, extra={'reply_markup': keyboard(
        [('One', 'buttonTypeDefault'), ('Phone', 'buttonTypeRequestPhone'), ('Where', 'buttonTypeRequestGeoLocation')],
        single_use=True, resize=True, placeholder='Choose')})
    mine = srv.add_message(g, 'for all', push=False, from_id=BOT, extra={'reply_markup': keyboard(
        [('All', 'buttonTypeDefault')])})
    srv.add_message(g, 'for another', push=False, from_id=BOT, extra={'reply_markup': keyboard(
        [('Not us', 'buttonTypeDefault')], selective=True)})
    c = t.start()
    c.cmd('open user %d' % BOT)
    c.cmd('older')
    kv, bt = markup(c, m['id'])
    t.eq((kv['kind'], kv['flags']), ('2', '3'), 'resize and single use')
    t.check('ph=Choose' in b(c, 'markup %d' % m['id']).first('MARKUP '), 'placeholder')
    t.eq([x['type'] for x in bt], [1, 7, 10], 'plain, phone, location not supported')
    t.eq(b(c, 'kb').kv('KB '), {'kb': str(m['id']), 'force': '0'}, 'in force')
    srv.new_message(k, style='updates', text='bye', extra={'reply_markup': {'_': 'replyKeyboardHide'}})
    c.cmd('poll 500')
    t.eq(b(c, 'kb').kv('KB ')['kb'], '0', 'hidden')
    f = srv.new_message(k, style='updates', text='your name?', extra={'reply_markup': {'_': 'replyKeyboardForceReply'}})
    c.cmd('poll 500')
    t.eq(b(c, 'kb').kv('KB '), {'kb': '0', 'force': str(f['id'])}, 'force reply')
    c.cmd('send Ada')
    t.eq(b(c, 'kb').kv('KB ')['force'], '0', 'answered')
    c.cmd('open group 700')
    c.cmd('older')
    t.eq(b(c, 'kb').kv('KB ')['kb'], str(mine['id']), 'a selective keyboard not meant for us is ignored')
    n = srv.new_message(g, 'for you', from_id=BOT, extra={'mentioned': True, 'reply_markup': keyboard(
        [('Us', 'buttonTypeDefault')], selective=True)})
    c.cmd('poll 500')
    t.eq(b(c, 'kb').kv('KB ')['kb'], str(n['id']), 'meant for us')


@scenario('share_phone_and_commands')
def sc_phone_commands(t):
    srv = setup(t)
    k = U(BOT)
    srv.add_message(k, 'hi', push=False)
    c = t.start()
    srv.users[srv.me].update(phone='390000000', first='Me')
    c.cmd('open user %d' % BOT)
    c.cmd('older')
    t.eq(b(c, 'phone 0').rc('PHONE'), 0, 'shared')
    t.eq([x[1:] for x in srv.bcalls if x[0] == 'contact'], [(k, '390000000', None)], 'our own number to the bot')
    r = b(c, 'cmds')
    t.eq(r.kv('CMDS '), {'rc': '0', 'n': '2'}, 'commands')
    t.eq([x['name'] for x in Res.rows(r.lines, 'CMD')], ['start', 'help'], 'odd names are dropped')
    b(c, 'cmds')
    t.eq(len([x for x in srv.bcalls if x[0] == 'fulluser']), 1, 'read once')


@scenario('group_commands_name_the_bot')
def sc_group_commands(t):
    srv = setup(t)
    srv.add_user(5001, 'Other', None, 'other_bot', bot=True)
    srv.bot_info[5001] = [('go', 'Go')]
    srv.add_chat(700, 'Team', member_ids=[srv.me, BOT, 5001])
    srv.add_message(G(700), 'hi', push=False, from_id=BOT)
    c = t.start()
    c.cmd('open group 700')
    c.cmd('older')
    r = b(c, 'cmds')
    t.eq([x['name'] for x in Res.rows(r.lines, 'CMD')], ['start@helper_bot', 'help@helper_bot', 'go@other_bot'], 'named')


if __name__ == '__main__':
    sys.exit(tc.main())
