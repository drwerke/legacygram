#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Reaction notifications (core/tgl_chats_reactn.inc) through `build/tgl_login repl` and the fake chat server.
Usage: python3 tests/test_reactn.py [-v] [-k substring] (as tests/test_chats.py, whose harness it uses)."""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_chats as tc  # noqa: E402
from test_chats import U, G, cs, events_of  # noqa: E402

tc.SCENARIOS[:] = []
scenario = tc.scenario
HEART, THUMB = '\u2764', '\U0001F44D'


def m_messages_getUnreadReactions(self, q):
    self.need_auth()
    srv = self.srv
    key = self.resolve(q['peer'])
    srv.__dict__.setdefault('unread_calls', []).append(key)
    msgs = [m for m in srv.msgs.get(key, []) if any(e['unread'] for e in m.get('reactions', {}).get('recent_reactions', []))]
    msgs = msgs[::-1][:q['limit']]
    users, chats = srv.entities([key], extra_users=[a for a in srv.users])
    return {'_': 'messages.messages', 'messages': msgs, 'topics': [], 'chats': chats, 'users': users}


def m_messages_readReactions(self, q):
    self.need_auth()
    srv = self.srv
    key = self.resolve(q['peer'])
    srv.__dict__.setdefault('rread_calls', []).append(key)
    srv.__dict__.setdefault('rx_unread', {})[key] = 0
    return {'_': 'messages.affectedHistory', 'pts': srv.pts, 'pts_count': 0, 'offset': 0}


for _n, _f in list(globals().items()):
    if _n.startswith('m_'):
        setattr(cs.ChatConn, _n, _f)
_dialog_tl = cs.ChatsServer.dialog_tl


def dialog_tl(self, key):
    o = _dialog_tl(self, key)
    o['unread_reactions_count'] = self.__dict__.get('rx_unread', {}).get(key, 0)
    return o


cs.ChatsServer.dialog_tl = dialog_tl


def react(srv, key, mid, who, push=True):
    """who: [(user id, emoji or document number, unread)] is the whole list of reactors."""
    m = next(x for x in srv.msgs[key] if x['id'] == mid)

    def rx(e):
        return {'_': 'reactionCustomEmoji', 'document_id': e} if isinstance(e, int) else {'_': 'reactionEmoji', 'emoticon': e}

    now = int(time.time())
    results = [{'_': 'reactionCount', 'reaction': rx(e), 'count': sum(1 for w in who if w[1] == e)}
               for e in dict.fromkeys(w[1] for w in who)]
    m['reactions'] = {'_': 'messageReactions', 'results': results, 'can_see_list': True, 'recent_reactions': [
        {'_': 'messagePeerReaction', 'unread': bool(w[2]), 'peer_id': {'_': 'peerUser', 'user_id': w[0]}, 'date': now + i,
         'reaction': rx(w[1])} for i, w in enumerate(who)]}
    srv.__dict__.setdefault('rx_unread', {})[key] = 1 if any(w[2] for w in who) else 0
    if push:
        srv.push_updates(srv.wrap_updates([{'_': 'updateMessageReactions', 'peer': srv.peer_tl(key), 'msg_id': mid,
                                            'reactions': m['reactions']}], [key]))


def setup(t, contact=True, **srvkw):
    srv = t.server(**srvkw)
    keys = tc.fill_users(srv, 4)
    mine = {k: srv.add_message(k, 'my words %d' % k[1], out=True, push=False)['id'] for k in keys}
    if contact:
        for k in keys:
            srv.users[k[1]]['contact'] = True
    c = t.start()
    return srv, keys, mine, c


def take(c):
    c.cmd('poll 300')
    return events_of(c)[1]


def dlg(c, key):
    return next(d for d in c.cmd('dialogs').dialogs() if d['peer'] == 'user:%d' % key[1])


@scenario('live_once_replace_read')
def sc_live(t):
    srv, keys, mine, c = setup(t)
    k = keys[0]
    events_of(c)
    react(srv, k, mine[k], [(k[1], HEART, True)])
    ev = take(c)
    t.eq([(e['rx'], e['emoji'], e['id'], e['known'], e['text']) for e in ev],
         [(1, HEART, mine[k], 1, 'my words %d' % k[1])], 'one event')
    t.eq(dlg(c, k)['rxun'], 1, 'heart in the list')
    react(srv, k, mine[k], [(k[1], HEART, True)])
    t.eq(len(take(c)), 0, 'never twice')
    react(srv, k, mine[k], [(k[1], THUMB, True)])
    t.eq([e['emoji'] for e in take(c)], [THUMB], 'a changed reaction is news')
    react(srv, k, mine[k], [(k[1], 77, True)])
    t.eq([(e['rx'], e['emoji']) for e in take(c)], [(2, '')], 'custom')
    react(srv, keys[1], mine[keys[1]], [(keys[1][1], HEART, True)])
    c.cmd('poll 300')
    react(srv, keys[1], mine[keys[1]], [(keys[1][1], THUMB, True)])
    c.cmd('poll 300')
    react(srv, keys[2], mine[keys[2]], [(keys[2][1], HEART, True)])
    c.cmd('poll 300')
    react(srv, keys[2], mine[keys[2]], [])
    ev = take(c)
    t.eq([(e['peer'], e['emoji']) for e in ev], [('user:%d' % keys[1][1], THUMB)], 'replaced, withdrawn cancelled')
    t.eq(len(srv.__dict__.get('unread_calls', [])), 0, 'no request per reaction')
    c.cmd('open user %d' % k[1])
    c.cmd('older')
    c.cmd('read')
    c.cmd('read')
    t.eq(srv.__dict__.get('rread_calls', []), [k], 'readReactions once')
    t.eq(dlg(c, k)['rxun'], 0, 'heart gone')


@scenario('read_position_and_delete')
def sc_purge(t):
    srv, keys, mine, c = setup(t)
    events_of(c)
    a, b = keys[0], keys[1]
    react(srv, a, mine[a], [(a[1], HEART, True)])
    react(srv, b, mine[b], [(b[1], HEART, True)])
    c.cmd('poll 300')
    later = srv.new_message(a, 'their answer', style='updates')
    c.cmd('poll 300')
    srv.mark_read_remote(a, later['id'])      # read position past our message: the reaction stays
    srv.delete_messages(b, [mine[b]])         # deleted: its reaction goes
    ev = take(c)
    t.eq([(e['peer'], e['rx']) for e in ev], [('user:%d' % a[1], 1)], 'what is left')


@scenario('rules')
def sc_rules(t):
    srv, keys, mine, c = setup(t, contact=False)
    events_of(c)
    a, b = keys[0], keys[1]
    react(srv, a, mine[a], [(a[1], HEART, True)])
    t.eq(len(take(c)), 1, 'everybody')
    react(srv, a, mine[a], [(a[1], THUMB, False)])
    t.eq(len(take(c)), 0, 'already read')
    react(srv, a, mine[a], [(srv.me, HEART, True)])
    t.eq(len(take(c)), 0, 'our own')
    theirs = srv.msgs[b][0]['id']
    c.cmd('open user %d' % b[1])
    c.cmd('older')                      # a message we hold and know to be theirs
    react(srv, b, theirs, [(b[1], HEART, True)])
    t.eq(len(take(c)), 0, 'not our message')
    srv.dialogs[b]['mute_until'] = int(time.time()) + 3600
    srv.push_updates(srv.wrap_updates([{'_': 'updateNotifySettings', 'peer': {'_': 'notifyPeer', 'peer': srv.peer_tl(b)},
                                        'notify_settings': {'_': 'peerNotifySettings',
                                                            'mute_until': int(time.time()) + 3600}}], [b]))
    c.cmd('poll 300')
    react(srv, b, mine[b], [(b[1], HEART, True)])
    t.eq(len(take(c)), 0, 'muted chat')


@scenario('server_settings')
def sc_settings(t):
    srv, keys, mine, c = setup(t, contact=False, rx_from='Contacts')
    events_of(c)
    a = keys[0]
    react(srv, a, mine[a], [(a[1], HEART, True)])
    t.eq(len(take(c)), 0, 'contacts only')
    srv.rx_from = None
    c.cmd('reconnect')
    c.cmd('sync')
    events_of(c)
    react(srv, a, mine[a], [(a[1], THUMB, True)])
    t.eq(len(take(c)), 0, 'nobody')
    srv.rx_from, srv.rx_previews, srv.rx_sound = 'All', False, 'notificationSoundNone'
    c.cmd('reconnect')
    c.cmd('sync')
    events_of(c)
    react(srv, a, mine[a], [(keys[2][1], HEART, True), (keys[1][1], HEART, True)])
    ev = take(c)
    t.eq([(e['nopv'], e['silent']) for e in ev], [(1, 1), (1, 1)], 'previews and sound')


@scenario('catch_up')
def sc_catchup(t):
    srv = t.server()
    keys = tc.fill_users(srv, 4)
    mine = {k: srv.add_message(k, 'old %d' % k[1], out=True, push=False, date=int(time.time()) - 1000)['id'] for k in keys}
    for k in keys:
        srv.add_message(k, 'newer', push=False, date=int(time.time()) - 500)
    react(srv, keys[0], mine[keys[0]], [(keys[0][1], HEART, True)], push=False)
    srv.msgs[keys[0]][-2]['reactions']['recent_reactions'][0]['date'] = int(time.time()) - 900
    c = t.start()
    t.eq(len(events_of(c)[1]), 0, 'the initial load never notifies')
    t.eq(len(srv.__dict__.get('unread_calls', [])), 0, 'and asks nothing')
    t.eq(dlg(c, keys[0])['rxun'], 1, 'heart from the list')
    for k in keys[1:]:
        react(srv, k, mine[k], [(k[1], THUMB, True)], push=False)
    c.cmd('reconnect')
    c.cmd('sync')
    ev = take(c)
    t.eq(sorted(e['emoji'] for e in ev), [THUMB, THUMB], 'the reactions of the gap, two chats at most')
    t.eq(len(srv.__dict__.get('unread_calls', [])), 2, 'two requests')
    c.cmd('reconnect')
    c.cmd('sync')
    t.eq(len(take(c)), 0, 'not again')
    t.eq(len(srv.__dict__.get('unread_calls', [])), 2, 'no more requests')


if __name__ == '__main__':
    sys.exit(tc.main())
