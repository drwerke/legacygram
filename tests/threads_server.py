# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Comments and reply threads for the fake server of the chat tests (tests/chats_server.py), used by tests/test_threads.py.
Written from the public documentation (core.telegram.org/api/discussion, /api/threads). The counters of a post and of its copy
in the group are computed from the messages the server holds."""
import time

import chats_server as cs


def header(reply_to, top=None):
    h = {'_': 'messageReplyHeader', 'reply_to_msg_id': reply_to}
    if top and top != reply_to:
        h['reply_to_top_id'] = top
    return h


def top_of(m):
    h = m.get('reply_to') or {}
    return h.get('reply_to_top_id') or h.get('reply_to_msg_id')


def comments(srv, gid, root):
    return [m for m in srv.msgs.get(('channel', gid), []) if m['_'] == 'message' and m['id'] > root and top_of(m) == root]


def replies_tl(srv, gid, root, post=True):
    ms = comments(srv, gid, root)
    r = {'_': 'messageReplies', 'replies': len(ms), 'replies_pts': srv.chpts[gid]}
    if post:
        r['comments'] = True
        r['channel_id'] = gid
    who = []
    for m in reversed(ms):
        f = m.get('from_id')
        if f and f not in who:
            who.append(f)
    if who:
        r['recent_repliers'] = who[:3]
    if ms:
        r['max_id'] = ms[-1]['id']
    if (gid, root) in srv.thread_read:
        r['read_max_id'] = srv.thread_read[(gid, root)]
    return r


def refresh(srv, gid, root):
    """Puts fresh counters on the post and on its copy."""
    bid, pid = srv.threads[(gid, root)]
    for m in srv.msgs.get(('channel', bid), []):
        if m['id'] == pid:
            m['replies'] = replies_tl(srv, gid, root)
    for m in srv.msgs.get(('channel', gid), []):
        if m['id'] == root:
            m['replies'] = replies_tl(srv, gid, root, post=False)


def add_post(srv, bid, gid, text, copies=1):
    """A channel post and its copy (copies > 1: an album) in the discussion group. Returns (post, root)."""
    post = srv.add_message(('channel', bid), text, push=False, extra={'post': True})
    roots = []
    for i in range(copies):
        roots.append(srv.add_message(('channel', gid), text if i == 0 else '', push=False,
                                     from_id=('channel', bid), extra={'fwd_from': {
                                         '_': 'messageFwdHeader', 'date': 1600000000,
                                         'from_id': {'_': 'peerChannel', 'channel_id': bid}}}))
    srv.threads[(gid, roots[0]['id'])] = (bid, post['id'])
    srv.albums_of[(bid, post['id'])] = [m['id'] for m in roots]
    refresh(srv, gid, roots[0]['id'])
    return post, roots[0]


def add_comment(srv, gid, root, text, uid=5000, reply_to=None, push=False, **kw):
    m = srv.add_message(('channel', gid), text, push=False, from_id=uid, out=uid == srv.me,
                        extra={'reply_to': header(reply_to or root, root)}, **kw)
    refresh(srv, gid, root)
    if push:
        srv.push_new(('channel', gid), m)
    return m


def find_msg(srv, key, mid):
    for m in srv.msgs.get(key, []):
        if m['id'] == mid:
            return m
    return None


def m_getDiscussionMessage(self, q):
    self.need_auth()
    srv = self.srv
    key = self.resolve(q['peer'])
    srv.thread_calls.append(('find', key, q['msg_id']))
    if srv.find_error:
        raise cs.RpcError(400, srv.find_error)
    found = None
    for (gid, root), (bid, pid) in srv.threads.items():
        if key == ('channel', bid) and q['msg_id'] == pid:
            found = gid, [find_msg(srv, ('channel', gid), i) for i in reversed(srv.albums_of[(bid, pid)])], root
    if found is None:
        m = find_msg(srv, key, q['msg_id'])
        if m is None or key[0] != 'channel' or srv.channels[key[1]]['broadcast'] or not comments(srv, key[1], q['msg_id']):
            raise cs.RpcError(400, 'MSG_ID_INVALID')
        found = key[1], [m], q['msg_id']
    gid, msgs, root = found
    msgs = [m for m in msgs if m]
    if not msgs:
        raise cs.RpcError(400, 'MSG_ID_INVALID')
    ms = comments(srv, gid, root)
    keys = [('channel', gid)] + ([key] if key != ('channel', gid) else [])
    users, chats = srv.entities(keys, extra_users=[srv.me])
    res = {'_': 'messages.discussionMessage', 'messages': msgs, 'unread_count': 0, 'chats': chats, 'users': users}
    if ms:
        res['max_id'] = ms[-1]['id']
    if (gid, root) in srv.thread_read:
        res['read_inbox_max_id'] = srv.thread_read[(gid, root)]
    if (gid, root) in srv.thread_read_out:
        res['read_outbox_max_id'] = srv.thread_read_out[(gid, root)]
    return srv.find_mutate(res) if srv.find_mutate else res


def m_getReplies(self, q):
    self.need_auth()
    srv = self.srv
    key = self.resolve(q['peer'])
    srv.thread_calls.append(('replies', key, q['msg_id'], q['offset_id']))
    if q['hash'] or q['add_offset'] or q['max_id'] or q['min_id'] or q['offset_date'] or not 1 <= q['limit'] <= 100:
        srv.violation('getReplies: paging fields')
    if srv.replies_error:
        raise cs.RpcError(400, srv.replies_error)
    if find_msg(srv, key, q['msg_id']) is None:
        raise cs.RpcError(400, 'MSG_ID_INVALID')
    ms = sorted(comments(srv, key[1], q['msg_id']), key=lambda m: -m['id'])
    at = len([m for m in ms if q['offset_id'] and m['id'] >= q['offset_id']])
    res = srv.history_obj(key, ms[at:at + q['limit']], len(ms))
    return srv.replies_mutate(res) if srv.replies_mutate else res


def m_readDiscussion(self, q):
    self.need_auth()
    srv = self.srv
    key = self.resolve(q['peer'])
    srv.thread_calls.append(('read', key, q['msg_id'], q['read_max_id']))
    srv.thread_read[(key[1], q['msg_id'])] = q['read_max_id']
    return True


def m_joinChannel(self, q):
    self.need_auth()
    srv = self.srv
    key = self.resolve_channel(q['channel'])
    srv.thread_calls.append(('join', key))
    c = srv.channels[key[1]]
    if c.get('join_request'):
        raise cs.RpcError(400, 'INVITE_REQUEST_SENT')
    c.pop('left', None)
    return {'_': 'messages.chatInviteJoinResultOk', 'updates': srv.wrap_updates([], [key])}


def install():
    header0, typing0, channel0 = cs.ChatConn.reply_header, cs.ChatConn.m_messages_setTyping, cs.ChatsServer.channel_tl

    def reply_header(self, key, q):
        srv = self.srv
        r = q.get('reply_to')
        c = srv.channels.get(key[1]) if key[0] == 'channel' else None
        if c and c.get('left') and c.get('join_to_send'):
            raise cs.RpcError(403, 'CHAT_GUEST_SEND_FORBIDDEN')
        if r is None or not r.get('top_msg_id'):
            return header0(self, key, q)
        top, to = r['top_msg_id'], r['reply_to_msg_id']
        if (key[1], top) not in srv.threads and not comments(srv, key[1], top):
            srv.violation('send: top_msg_id %s is no thread' % top)
        m = find_msg(srv, key, to)
        if m is None:
            raise cs.RpcError(400, 'MESSAGE_ID_INVALID')
        if to != top and top_of(m) != top:
            srv.violation('send: answers %s outside thread %s' % (to, top))
        srv.thread_calls.append(('send', key, top, to))
        return header(to, top)

    def set_typing(self, q):
        self.srv.typing_tops.append(q.get('top_msg_id'))
        return typing0(self, q)

    def channel_tl(self, cid, as_min=False):
        o = channel0(self, cid, as_min)
        for f in ('join_to_send', 'join_request'):
            if self.channels[cid].get(f) and not o.get('min'):
                o[f] = True
        return o

    add0 = cs.ChatsServer.add_message

    def add_message(self, key, *a, **kw):
        m = add0(self, key, *a, **kw)
        if key[0] == 'channel' and (key[1], top_of(m)) in getattr(self, 'threads', {}):
            refresh(self, key[1], top_of(m))
        return m

    cs.ChatsServer.add_message = add_message
    cs.ChatConn.reply_header = reply_header
    cs.ChatConn.m_messages_setTyping = set_typing
    cs.ChatsServer.channel_tl = channel_tl
    for name, fn in (('m_messages_getDiscussionMessage', m_getDiscussionMessage), ('m_messages_getReplies', m_getReplies),
                     ('m_messages_readDiscussion', m_readDiscussion), ('m_channels_joinChannel', m_joinChannel)):
        if name != 'm_channels_joinChannel':
            assert not hasattr(cs.ChatConn, name), name
        setattr(cs.ChatConn, name, fn)


def setup(srv):
    srv.threads, srv.albums_of, srv.thread_read, srv.thread_read_out = {}, {}, {}, {}
    srv.thread_calls, srv.typing_tops = [], []
    srv.find_error = srv.replies_error = srv.find_mutate = srv.replies_mutate = None
