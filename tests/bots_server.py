# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Bots for the fake chat server (tests/chats_server.py), written from core.telegram.org/api/bots/buttons and the method
pages. Importing this module adds the methods to chats_server.ChatConn.

srv.callbacks = data -> answer fields, or an error name; srv.bcalls = every bot request; srv.bot_info[uid] = commands."""
import chats_server as cs
from login_server import RpcError


def log(srv, *what):
    srv.__dict__.setdefault('bcalls', []).append(what)


def m_messages_getBotCallbackAnswer(self, q):
    self.need_auth()
    srv = self.srv
    key = self.resolve(q['peer'])
    if q.get('password') is not None or q.get('game'):
        srv.violation('getBotCallbackAnswer: password or game must never be sent')
    log(srv, 'callback', key, q['msg_id'], bytes(q['data']))
    a = srv.__dict__.get('callbacks', {}).get(bytes(q['data']))
    if isinstance(a, str):
        raise RpcError(400, a)
    if a is None:
        raise RpcError(400, 'DATA_INVALID')
    return dict({'_': 'messages.botCallbackAnswer', 'cache_time': 0}, **a)


def commands(srv, uid):
    return {'_': 'botInfo', 'user_id': uid,
            'commands': [{'_': 'botCommand', 'command': c, 'description': d} for c, d in srv.bot_info.get(uid, ())]}


_user_tl = cs.ChatsServer.user_tl


def user_tl(srv, uid, as_min=False):
    o = _user_tl(srv, uid, as_min)
    if o.get('bot'):
        o['bot_info_version'] = 1          # shares its flag with `bot`
    return o


cs.ChatsServer.user_tl = user_tl
_full_user = cs.ChatConn.m_users_getFullUser
_full_chat = cs.ChatConn.m_messages_getFullChat


def m_users_getFullUser(self, q):
    r = _full_user(self, q)
    uid = r['full_user']['id']
    if uid in self.srv.__dict__.get('bot_info', {}):
        log(self.srv, 'fulluser', uid)
        r['full_user']['bot_info'] = commands(self.srv, uid)
    return r


def m_messages_getFullChat(self, q):
    r = _full_chat(self, q)
    info = [commands(self.srv, u) for u in sorted(self.srv.__dict__.get('bot_info', {}))]
    if info:
        r['full_chat']['bot_info'] = info
    return r


_send_media = cs.ChatConn.m_messages_sendMedia


def m_messages_sendMedia(self, q):
    media = q['media']
    if media['_'] != 'inputMediaContact':
        return _send_media(self, q)
    self.need_auth()
    srv = self.srv
    key = self.resolve(q['peer'])
    rh = q.get('reply_to')
    log(srv, 'contact', key, media['phone_number'].decode() if isinstance(media['phone_number'], bytes) else media['phone_number'],
        rh and rh['reply_to_msg_id'])
    m = srv.add_message(key, '', out=True, push=False, media={'_': 'messageMediaContact', 'phone_number': media['phone_number'],
                        'first_name': media['first_name'], 'last_name': media['last_name'], 'vcard': '', 'user_id': srv.me})
    return srv.wrap_updates([{'_': 'updateMessageID', 'id': m['id'], 'random_id': q['random_id']},
                             srv.update_for_message(key, m)], [key])


for f in (m_messages_getBotCallbackAnswer, m_users_getFullUser, m_messages_getFullChat, m_messages_sendMedia):
    setattr(cs.ChatConn, f.__name__, f)
