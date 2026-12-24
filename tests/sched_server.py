# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Scheduled messages for the fake chat server (tests/chats_server.py), written from the public documentation
(core.telegram.org/api/scheduled-messages and the method pages). Importing this module adds the methods.

srv.sched = {key: [Message]} (ids of their own, from 1: they collide with ordinary ids on purpose); srv.scalls = the
requests seen; srv.serrors = {method: error} answered once."""
import time

import chats_server as cs
from login_server import RpcError

ONLINE = 0x7ffffffe


def table(srv):
    return srv.__dict__.setdefault('sched', {})


def enter(conn, q, method):
    conn.need_auth()
    srv = conn.srv
    srv.__dict__.setdefault('scalls', []).append((method, dict(q)))
    err = srv.__dict__.get('serrors', {}).pop(method, None)
    if err:
        raise RpcError(400, err)
    return conn.resolve(q['peer'])


def make(srv, key, text, date):
    mid = srv.__dict__.get('sched_next', 0) + 1
    srv.sched_next = mid
    m = {'_': 'message', 'id': mid, 'peer_id': srv.peer_tl(key), 'from_id': srv.peer_tl(('user', srv.me)), 'out': True,
         'date': date, 'message': text}
    table(srv).setdefault(key, []).append(m)
    return m


def new_update(m):
    return {'_': 'updateNewScheduledMessage', 'message': m}


def deleted_update(srv, key, ids, sent=None):
    u = {'_': 'updateDeleteScheduledMessages', 'peer': srv.peer_tl(key), 'messages': ids}
    if sent:
        u['sent_messages'] = sent
    return u


def go_out(srv, key, mid):
    """The scheduled message is sent: an ordinary message with a new id. Returns the updates."""
    m = next(x for x in table(srv)[key] if x['id'] == mid)
    table(srv)[key].remove(m)
    real = srv.add_message(key, m['message'], out=True, push=False, date=int(time.time()), extra={'from_scheduled': True})
    return [srv.update_for_message(key, real), deleted_update(srv, key, [mid], [real['id']])]


def find(srv, key, mid):
    for m in table(srv).get(key, []):
        if m['id'] == mid:
            return m
    raise RpcError(400, 'MESSAGE_ID_INVALID')


def check_date(srv, date):
    if date != ONLINE and date > time.time() + 366 * 86400:
        raise RpcError(400, 'SCHEDULE_DATE_TOO_LATE')


def m_send(self, q):
    if q.get('schedule_date') is None:
        if q.get('silent'):                                      # the ordinary send with "without sound"
            self.srv.__dict__.setdefault('silent_sends', []).append(q['message'])
            q = dict(q)
            del q['silent']
        return PLAIN_SEND(self, q)
    srv = self.srv
    key = enter(self, q, 'send')
    if not q.get('clear_draft'):
        srv.violation('scheduled send: clear_draft not set')
    check_date(srv, q['schedule_date'])
    if len(table(srv).get(key, [])) >= 100:
        raise RpcError(400, 'SCHEDULE_TOO_MUCH')
    m = make(srv, key, q['message'], q['schedule_date'])
    if q.get('entities'):
        m['entities'] = q['entities']
    if q.get('reply_to'):
        m['reply_to'] = {'_': 'messageReplyHeader', 'reply_to_msg_id': q['reply_to']['reply_to_msg_id']}
    return srv.wrap_updates([{'_': 'updateMessageID', 'id': m['id'], 'random_id': q['random_id']}, new_update(m)], [key])


def m_history(self, q):
    key = enter(self, q, 'history')
    lst = list(table(self.srv).get(key, []))
    if q['hash'] and q['hash'] == self.srv.__dict__.get('hashes', {}).get(key):
        return {'_': 'messages.messagesNotModified', 'count': len(lst)}
    h = 0
    for m in sorted(lst, key=lambda x: -x['id']):
        for v in (m['id'], m.get('edit_date', 0), m['date']):
            h ^= h >> 21
            h ^= (h << 35) & (2 ** 64 - 1)
            h ^= h >> 4
            h = (h + v) & (2 ** 64 - 1)
    self.srv.__dict__.setdefault('hashes', {})[key] = h - 2 ** 64 if h >= 2 ** 63 else h
    users, chats = self.srv.entities([key], extra_users=[self.srv.me])
    return {'_': 'messages.messages', 'messages': lst, 'topics': [], 'users': users, 'chats': chats}


def m_send_now(self, q):
    key = enter(self, q, 'sendnow')
    ups = []
    for mid in q['id']:
        find(self.srv, key, mid)
        ups += go_out(self.srv, key, mid)
    return self.srv.wrap_updates(ups, [key])


def m_delete(self, q):
    key = enter(self, q, 'delete')
    for mid in q['id']:
        table(self.srv)[key].remove(find(self.srv, key, mid))
    return self.srv.wrap_updates([deleted_update(self.srv, key, q['id'])], [key])


def m_edit(self, q):
    if q.get('schedule_date') is None:
        return PLAIN_EDIT(self, q)
    key = enter(self, q, 'edit')
    m = find(self.srv, key, q['id'])
    check_date(self.srv, q['schedule_date'])
    if q.get('message') is None and q['schedule_date'] == m['date']:
        raise RpcError(400, 'MESSAGE_NOT_MODIFIED')
    if q.get('message') is not None:
        m['message'] = q['message']
        m.pop('entities', None)
        if q.get('entities'):
            m['entities'] = q['entities']
        m['edit_date'] = int(time.time())
    m['date'] = q['schedule_date']
    return self.srv.wrap_updates([new_update(m)], [key])


PLAIN_SEND = cs.ChatConn.m_messages_sendMessage
PLAIN_EDIT = cs.ChatConn.m_messages_editMessage
cs.ChatConn.m_messages_sendMessage = m_send
cs.ChatConn.m_messages_editMessage = m_edit
cs.ChatConn.m_messages_getScheduledHistory = m_history
cs.ChatConn.m_messages_sendScheduledMessages = m_send_now
cs.ChatConn.m_messages_deleteScheduledMessages = m_delete
