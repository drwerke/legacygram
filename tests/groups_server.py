# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Groups, channels, invite links and mentions for the fake chat server (tests/chats_server.py), written from the public
documentation (core.telegram.org/api/channel, /api/invites, /api/mentions, /api/rights and the method pages).
Importing this module adds the methods to chats_server.ChatConn.

A basic group or channel record may carry: member_ids, roles {user id: 'creator' | rights dict}, about, invite, username.
srv.privacy = user ids that refuse to be added; srv.gcalls = every management request; srv.invites = hash -> invite."""
import chats_server as cs
from login_server import RpcError


def log(srv, *what):
    srv.__dict__.setdefault('gcalls', []).append(what)


def service(srv, key, action):
    return srv.add_message(key, '', out=True, service=action, push=False)


def updates(conn, key, m=None):
    srv = conn.srv
    ups = [srv.update_for_message(key, m)] if m else [{'_': 'updateChannel', 'channel_id': key[1]} if key[0] == 'channel'
                                                      else {'_': 'updateChat', 'chat_id': key[1]}]
    return srv.wrap_updates(ups, [key])


def rec(srv, key):
    return (srv.channels if key[0] == 'channel' else srv.chats)[key[1]]


def chat_key(conn, q):
    if q['chat_id'] not in conn.srv.chats:
        raise RpcError(400, 'CHAT_ID_INVALID')
    return ('chat', q['chat_id'])


def need(srv, key, right=None, owner=False):
    c = rec(srv, key)
    if c.get('creator'):
        return
    if owner or (right and not (c.get('admin_rights') or {}).get(right)):
        raise RpcError(400, 'CHAT_ADMIN_REQUIRED')


def take_error(srv, method):
    err = srv.__dict__.get('gerrors', {}).pop(method, None)
    if err:
        raise RpcError(420 if err.startswith('FLOOD') else 400, err)


def missing(srv, ids):
    return [{'_': 'missingInvitee', 'user_id': u} for u in ids if u in srv.__dict__.get('privacy', ())]


def new_id(srv, table):
    return max(list(table) + [9000]) + 1


def m_messages_createChat(self, q):
    self.need_auth()
    srv = self.srv
    ids = [self.resolve_user(u) for u in q['users']]
    take_error(srv, 'createChat')
    added = [u for u in ids if u not in srv.__dict__.get('privacy', ())]
    cid = new_id(srv, srv.chats)
    srv.add_chat(cid, q['title'], participants=len(added) + 1, creator=True, member_ids=[srv.me] + added,
                 roles={srv.me: 'creator'})
    m = service(srv, ('chat', cid), {'_': 'messageActionChatCreate', 'title': q['title'], 'users': added})
    log(srv, 'createChat', q['title'], added)
    return {'_': 'messages.invitedUsers', 'updates': updates(self, ('chat', cid), m), 'missing_invitees': missing(srv, ids)}


def m_channels_createChannel(self, q):
    self.need_auth()
    srv = self.srv
    take_error(srv, 'createChannel')
    if not q.get('broadcast') or q.get('megagroup'):
        srv.violation('createChannel: not a broadcast channel')
    cid = new_id(srv, srv.channels)
    srv.add_channel(cid, q['title'], broadcast=True, creator=True, about=q['about'], member_ids=[srv.me],
                    roles={srv.me: 'creator'}, participants=1)
    m = service(srv, ('channel', cid), {'_': 'messageActionChannelCreate', 'title': q['title']})
    log(srv, 'createChannel', q['title'], q['about'])
    return updates(self, ('channel', cid), m)


def name_taken(srv, name):
    return any((x.get('username') or '').lower() == name.lower()
               for t in (srv.users, srv.channels) for x in t.values())


def m_channels_checkUsername(self, q):
    self.need_auth()
    if q['channel']['_'] != 'inputChannelEmpty':
        self.resolve_channel(q['channel'])
    log(self.srv, 'checkUsername', q['username'])
    return not name_taken(self.srv, q['username'])


def m_channels_updateUsername(self, q):
    self.need_auth()
    key = self.resolve_channel(q['channel'])
    need(self.srv, key, owner=True)
    take_error(self.srv, 'updateUsername')
    if name_taken(self.srv, q['username']):
        raise RpcError(400, 'USERNAME_OCCUPIED')
    rec(self.srv, key)['username'] = q['username']
    return True


def set_title(self, key, title):
    need(self.srv, key, 'change_info')
    rec(self.srv, key)['title'] = title
    log(self.srv, 'title', key, title)
    return updates(self, key, service(self.srv, key, {'_': 'messageActionChatEditTitle', 'title': title}))


def m_messages_editChatTitle(self, q):
    self.need_auth()
    return set_title(self, chat_key(self, q), q['title'])


def m_channels_editTitle(self, q):
    self.need_auth()
    return set_title(self, self.resolve_channel(q['channel']), q['title'])


def m_messages_editChatAbout(self, q):
    self.need_auth()
    key = self.resolve(q['peer'])
    need(self.srv, key, 'change_info')
    if rec(self.srv, key).get('about', '') == q['about']:
        raise RpcError(400, 'CHAT_ABOUT_NOT_MODIFIED')
    rec(self.srv, key)['about'] = q['about']
    return True


def set_photo(self, key, photo):
    srv = self.srv
    need(srv, key, 'change_info')
    if photo['_'] != 'inputChatUploadedPhoto':
        srv.violation('chat photo: %s' % photo['_'])
    f = photo['file']
    up = srv.uploads.get(f['id'])
    if up is None or len(up['parts']) != f['parts']:
        raise RpcError(400, 'FILE_PARTS_INVALID')
    data = b''.join(up['parts'][i] for i in range(f['parts']))
    srv.__dict__.setdefault('chat_photos', []).append((key, data))
    rec(srv, key)['photo'] = {'_': 'chatPhoto', 'photo_id': f['id'] & 0x7fffffffffff, 'dc_id': 2}
    return updates(self, key)


def m_messages_editChatPhoto(self, q):
    self.need_auth()
    return set_photo(self, chat_key(self, q), q['photo'])


def m_channels_editPhoto(self, q):
    self.need_auth()
    return set_photo(self, self.resolve_channel(q['channel']), q['photo'])


def m_messages_addChatUser(self, q):
    self.need_auth()
    srv, key = self.srv, chat_key(self, q)
    uid = self.resolve_user(q['user_id'])
    take_error(srv, 'addChatUser')
    c = rec(srv, key)
    if uid in srv.__dict__.get('privacy', ()):
        raise RpcError(403, 'USER_PRIVACY_RESTRICTED')
    if uid in c.setdefault('member_ids', []):
        raise RpcError(400, 'USER_ALREADY_PARTICIPANT')
    c['member_ids'].append(uid)
    c['participants'] += 1
    log(srv, 'addChatUser', key, uid)
    m = service(srv, key, {'_': 'messageActionChatAddUser', 'users': [uid]})
    return {'_': 'messages.invitedUsers', 'updates': updates(self, key, m), 'missing_invitees': []}


def m_channels_inviteToChannel(self, q):
    self.need_auth()
    srv, key = self.srv, self.resolve_channel(q['channel'])
    ids = [self.resolve_user(u) for u in q['users']]
    need(srv, key, 'invite_users')
    take_error(srv, 'inviteToChannel')
    c = rec(srv, key)
    added = [u for u in ids if u not in srv.__dict__.get('privacy', ()) and u not in c.setdefault('member_ids', [])]
    c['member_ids'] += added
    log(srv, 'inviteToChannel', key, added)
    return {'_': 'messages.invitedUsers', 'updates': updates(self, key), 'missing_invitees': missing(srv, ids)}


def m_messages_deleteChatUser(self, q):
    self.need_auth()
    srv, key = self.srv, chat_key(self, q)
    uid = self.resolve_user(q['user_id'])
    c = rec(srv, key)
    if uid != srv.me:
        need(srv, key, 'ban_users')
    else:
        c['left'] = True
    c['member_ids'] = [u for u in c.get('member_ids', []) if u != uid]
    c['participants'] = max(c['participants'] - 1, 0)
    log(srv, 'deleteChatUser', key, uid)
    return updates(self, key, service(srv, key, {'_': 'messageActionChatDeleteUser', 'user_id': uid}))


def m_messages_deleteHistory(self, q):
    self.need_auth()
    srv = self.srv
    key = self.resolve(q['peer'])
    log(srv, 'deleteHistory', key)
    srv.dialogs.pop(key, None)
    return {'_': 'messages.affectedHistory', 'pts': srv.pts, 'pts_count': 0, 'offset': 0}


def m_channels_editBanned(self, q):
    self.need_auth()
    srv, key = self.srv, self.resolve_channel(q['channel'])
    who = self.resolve(q['participant'])
    need(srv, key, 'ban_users')
    view = bool(q['banned_rights'].get('view_messages'))
    c = rec(srv, key)
    if view:
        c['member_ids'] = [u for u in c.get('member_ids', []) if u != who[1]]
    log(srv, 'editBanned', key, who[1], view)
    return updates(self, key)


def m_messages_editChatAdmin(self, q):
    self.need_auth()
    srv, key = self.srv, chat_key(self, q)
    uid = self.resolve_user(q['user_id'])
    need(srv, key, owner=True)
    roles = rec(srv, key).setdefault('roles', {})
    if q['is_admin']:
        roles[uid] = {}
    else:
        roles.pop(uid, None)
    log(srv, 'editChatAdmin', key, uid, q['is_admin'])
    return True


def m_channels_editAdmin(self, q):
    self.need_auth()
    srv, key = self.srv, self.resolve_channel(q['channel'])
    uid = self.resolve_user(q['user_id'])
    need(srv, key, 'add_admins')
    take_error(srv, 'editAdmin')
    rights = {k: True for k, v in q['admin_rights'].items() if v is True}
    roles = rec(srv, key).setdefault('roles', {})
    if rights:
        roles[uid] = rights
    else:
        roles.pop(uid, None)
    log(srv, 'editAdmin', key, uid, sorted(rights))
    return updates(self, key)


def m_channels_leaveChannel(self, q):
    self.need_auth()
    srv, key = self.srv, self.resolve_channel(q['channel'])
    c = rec(srv, key)
    if c.get('creator'):
        raise RpcError(400, 'USER_CREATOR')
    c['left'] = True
    srv.dialogs.pop(key, None)
    log(srv, 'leaveChannel', key)
    return updates(self, key)


def m_channels_deleteChannel(self, q):
    self.need_auth()
    srv, key = self.srv, self.resolve_channel(q['channel'])
    need(srv, key, owner=True)
    srv.dialogs.pop(key, None)
    rec(srv, key)['left'] = True
    log(srv, 'deleteChannel', key)
    return updates(self, key)


def m_messages_deleteChat(self, q):
    self.need_auth()
    srv, key = self.srv, chat_key(self, q)
    need(srv, key, owner=True)
    srv.dialogs.pop(key, None)
    rec(srv, key)['deactivated'] = True
    log(srv, 'deleteChat', key)
    return True


def participant(srv, c, uid, basic):
    role = c.get('roles', {}).get(uid)
    pre = 'chatParticipant' if basic else 'channelParticipant'
    p = {'user_id': uid}
    if role == 'creator':
        p['_'] = pre + 'Creator'
        if not basic:
            p['admin_rights'] = {'_': 'chatAdminRights', 'change_info': True}
    elif role is not None:
        p['_'] = pre + 'Admin'
        p['date'] = 1600000000
        if basic:
            p['inviter_id'] = srv.me
        if not basic:
            p.update({'promoted_by': srv.me, 'can_edit': True,
                      'admin_rights': dict({'_': 'chatAdminRights'}, **role)})
    else:
        p['_'] = pre
        p['date'] = 1600000000
        if basic:
            p['inviter_id'] = srv.me
    return p


_full_chat = cs.ChatConn.m_messages_getFullChat


def m_messages_getFullChat(self, q):
    res = _full_chat(self, q)
    srv, c = self.srv, self.srv.chats[q['chat_id']]
    if 'member_ids' in c:
        res['full_chat']['participants']['participants'] = [participant(srv, c, u, True) for u in c['member_ids']]
        res['users'], res['chats'] = srv.entities([('chat', q['chat_id'])], extra_users=c['member_ids'])
    return res


def m_channels_getParticipants(self, q):
    self.need_auth()
    srv = self.srv
    key = self.resolve_channel(q['channel'])
    c = rec(srv, key)
    ids = c.get('member_ids', [])
    f = q['filter']
    if f['_'] == 'channelParticipantsSearch':
        ids = [u for u in ids if f['q'].lower() in (srv.users[u]['first'] or '').lower()]
    srv.seen_calls.append(('getParticipants', key[1], f['_'], q['limit']))
    page = ids[q['offset']:q['offset'] + q['limit']]
    users, chats = srv.entities([key], extra_users=page)
    return {'_': 'channels.channelParticipants', 'count': len(ids),
            'participants': [participant(srv, c, u, False) for u in page], 'chats': chats, 'users': users}


def invite_obj(srv, link, **kw):
    o = {'_': 'chatInviteExported', 'link': link, 'admin_id': srv.me, 'date': 1600000000, 'permanent': True}
    o.update(kw)
    return o


def new_link(srv, c):
    srv.nlink = srv.__dict__.get('nlink', 0) + 1
    c['invite'] = 'https://t.me/+Link%dabc' % srv.nlink
    return c['invite']


def m_messages_exportChatInvite(self, q):
    self.need_auth()
    srv = self.srv
    key = self.resolve(q['peer'])
    need(srv, key, 'invite_users')
    link = new_link(srv, rec(srv, key))
    log(srv, 'export', key, link)
    return invite_obj(srv, link)


def m_messages_editExportedChatInvite(self, q):
    self.need_auth()
    srv = self.srv
    key = self.resolve(q['peer'])
    need(srv, key, 'invite_users')
    c = rec(srv, key)
    if not q.get('revoked') or q['link'] != c.get('invite'):
        raise RpcError(400, 'INVITE_HASH_EXPIRED')
    log(srv, 'revoke', key, q['link'])
    old = invite_obj(srv, q['link'], revoked=True)
    return {'_': 'messages.exportedChatInviteReplaced', 'invite': old, 'new_invite': invite_obj(srv, new_link(srv, c)),
            'users': []}


def m_messages_checkChatInvite(self, q):
    self.need_auth()
    srv = self.srv
    inv = srv.__dict__.get('invites', {}).get(q['hash'])
    if inv is None:
        raise RpcError(400, 'INVITE_HASH_EXPIRED')
    log(srv, 'checkInvite', q['hash'])
    key = inv['key']
    c = rec(srv, key)
    if not c.get('left'):
        return {'_': 'chatInviteAlready', 'chat': srv.entities([key])[1][0]}
    o = {'_': 'chatInvite', 'title': c['title'], 'participants_count': c.get('participants', 1), 'color': 0,
         'photo': srv.photo_tl(inv['photo']) if inv.get('photo') else {'_': 'photoEmpty', 'id': 0}}
    if key[0] == 'channel':
        o['channel'] = True
        if c['broadcast']:
            o['broadcast'] = True
    if inv.get('request'):
        o['request_needed'] = True
    return o


def join(self, key):
    srv = self.srv
    c = rec(srv, key)
    c['left'] = False
    c.setdefault('member_ids', []).append(srv.me)
    m = service(srv, key, {'_': 'messageActionChatJoinedByLink', 'inviter_id': 1})
    return {'_': 'messages.chatInviteJoinResultOk', 'updates': updates(self, key, m)}


def m_messages_importChatInvite(self, q):
    self.need_auth()
    srv = self.srv
    inv = srv.__dict__.get('invites', {}).get(q['hash'])
    if inv is None:
        raise RpcError(400, 'INVITE_HASH_EXPIRED')
    take_error(srv, 'importChatInvite')
    log(srv, 'importInvite', q['hash'])
    if inv.get('request'):
        raise RpcError(400, 'INVITE_REQUEST_SENT')
    if not rec(srv, inv['key']).get('left'):
        raise RpcError(400, 'USER_ALREADY_PARTICIPANT')
    return join(self, inv['key'])


def m_channels_joinChannel(self, q):
    self.need_auth()
    key = self.resolve_channel(q['channel'])
    take_error(self.srv, 'joinChannel')
    log(self.srv, 'joinChannel', key)
    return join(self, key)


def unread_mentions(srv, key):
    return [m for m in srv.msgs.get(key, []) if m.get('mentioned') and m.get('media_unread')]


def m_messages_getUnreadMentions(self, q):
    self.need_auth()
    srv = self.srv
    key = self.resolve(q['peer'])
    lst = sorted(unread_mentions(srv, key), key=lambda m: -m['id'])[:q['limit']]
    log(srv, 'getUnreadMentions', key)
    users, chats = srv.entities([key])
    return {'_': 'messages.messages', 'messages': lst, 'topics': [], 'chats': chats, 'users': users}


def m_messages_readMentions(self, q):
    self.need_auth()
    srv = self.srv
    key = self.resolve(q['peer'])
    for m in unread_mentions(srv, key):
        m.pop('media_unread')
    log(srv, 'readMentions', key)
    if key[0] == 'channel':
        return {'_': 'messages.affectedHistory', 'pts': srv.chpts[key[1]], 'pts_count': 0, 'offset': 0}
    srv.pts += 1
    return {'_': 'messages.affectedHistory', 'pts': srv.pts, 'pts_count': 1, 'offset': 0}


_mark = cs.ChatsServer._mark_listened if hasattr(cs.ChatsServer, '_mark_listened') else None
_mark_conn = cs.ChatConn._mark_listened


def _mark_listened(self, key_ok, ids):
    for k, lst in self.srv.msgs.items():
        if key_ok(k):
            for m in lst:
                if m['id'] in ids and m.get('mentioned'):
                    m.pop('media_unread', None)
    return _mark_conn(self, key_ok, ids)


_dialog_tl = cs.ChatsServer.dialog_tl


def dialog_tl(self, key):
    o = _dialog_tl(self, key)
    o['unread_mentions_count'] = len(unread_mentions(self, key))
    return o


cs.ChatsServer.dialog_tl = dialog_tl
for _n, _f in list(globals().items()):
    if _n.startswith('m_') or _n == '_mark_listened':
        setattr(cs.ChatConn, _n, _f)
