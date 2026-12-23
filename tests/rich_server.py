# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Reactions for the fake server of the chat tests (tests/chats_server.py), used by tests/test_rich.py."""
import time

import chats_server as cs

EMOJI = ('\U0001F44D', '\u2764', '\U0001F525', '\U0001F60E', '\U0001F44E')     # the fourth is for paying accounts


def who_of(srv, key, mid):
    """{emoji: [user ids]} of one message (kept outside the Message dict, which goes on the wire as it is)."""
    return srv.__dict__.setdefault('rx_who', {}).setdefault((key, mid), {})


def counts(srv, key, mid):
    """MessageReactions of a message."""
    results = []
    for emoji, who in who_of(srv, key, mid).items():
        if not who:
            continue
        r = {'_': 'reactionCount', 'reaction': {'_': 'reactionEmoji', 'emoticon': emoji}, 'count': len(who)}
        if srv.me in who:
            r['chosen_order'] = 0
        results.append(r)
    return {'_': 'messageReactions', 'results': results, 'can_see_list': True}


def set_reactions(srv, key, mid, rx, push=False):
    """Who reacted to a message; push=True also sends updateMessageReactions."""
    m = next(x for x in srv.msgs[key] if x['id'] == mid)
    srv.__dict__.setdefault('rx_who', {})[(key, mid)] = rx
    m['reactions'] = counts(srv, key, mid)
    if push:
        srv.push_updates(srv.wrap_updates([{'_': 'updateMessageReactions', 'peer': srv.peer_tl(key), 'msg_id': mid,
                                            'reactions': m['reactions']}], [key]))
    return m


def m_getAvailableReactions(self, q):
    self.need_auth()
    self.srv.rx_calls.append(('available',))
    doc = {'_': 'documentEmpty', 'id': 1}
    return {'_': 'messages.availableReactions', 'hash': 1, 'reactions': [
        {'_': 'availableReaction', 'reaction': e, 'title': 'r', 'static_icon': doc, 'appear_animation': doc,
         'select_animation': doc, 'activate_animation': doc, 'effect_animation': doc, **({'premium': True} if i == 3 else {})}
        for i, e in enumerate(EMOJI)]}


def m_sendReaction(self, q):
    self.need_auth()
    srv = self.srv
    key = self.resolve(q['peer'])
    m = self.find_msg(key, q['msg_id'])
    if m is None:
        raise cs.RpcError(400, 'MESSAGE_ID_INVALID')
    mine = [r['emoticon'] for r in q.get('reaction') or []]
    srv.rx_calls.append(('send', key, q['msg_id'], mine))
    if srv.rx_error:
        raise cs.RpcError(400, srv.rx_error)
    rx = who_of(srv, key, q['msg_id'])
    for who in rx.values():
        if srv.me in who:
            who.remove(srv.me)
    for e in mine:
        rx.setdefault(e, []).append(srv.me)
    m['reactions'] = counts(srv, key, q['msg_id'])
    return srv.wrap_updates([{'_': 'updateMessageReactions', 'peer': srv.peer_tl(key), 'msg_id': q['msg_id'],
                              'reactions': m['reactions']}], [key])


def m_getMessagesReactions(self, q):
    self.need_auth()
    srv = self.srv
    key = self.resolve(q['peer'])
    srv.rx_calls.append(('poll', key, list(q['id'])))
    ups = []
    for mid in q['id']:
        m = self.find_msg(key, mid)
        if m is not None and 'reactions' in m:
            ups.append({'_': 'updateMessageReactions', 'peer': srv.peer_tl(key), 'msg_id': mid, 'reactions': m['reactions']})
    return srv.wrap_updates(ups, [key])


def m_getMessageReactionsList(self, q):
    self.need_auth()
    srv = self.srv
    key = self.resolve(q['peer'])
    m = self.find_msg(key, q['id'])
    if m is None:
        raise cs.RpcError(400, 'MSG_ID_INVALID')
    srv.rx_calls.append(('list', key, q['id']))
    out, ids = [], []
    for emoji, who in who_of(srv, key, q['id']).items():
        for uid in who:
            ids.append(uid)
            out.append({'_': 'messagePeerReaction', 'peer_id': {'_': 'peerUser', 'user_id': uid}, 'date': int(time.time()) - 60,
                        'reaction': {'_': 'reactionEmoji', 'emoticon': emoji}})
    users, chats = srv.entities([('user', u) for u in ids])
    return {'_': 'messages.messageReactionsList', 'count': len(out), 'reactions': out, 'chats': chats, 'users': users}


def install():
    for name, fn in (('m_messages_getAvailableReactions', m_getAvailableReactions), ('m_messages_sendReaction', m_sendReaction),
                     ('m_messages_getMessagesReactions', m_getMessagesReactions),
                     ('m_messages_getMessageReactionsList', m_getMessageReactionsList)):
        assert not hasattr(cs.ChatConn, name), name
        setattr(cs.ChatConn, name, fn)
    cs.ChatsServer.rx_error = None
