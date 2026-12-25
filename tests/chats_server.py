#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Fake Telegram chat API (dialogs, history, sending, updates) on top of tests/login_server.py.

Written from the public documentation only (core.telegram.org/api/updates, /api/offsets, /method/messages.getDialogs,
/method/messages.getHistory, /method/messages.sendMessage, /method/messages.readHistory, /api/channel, ...), never
from the C code under test. Every request is decoded strictly by the schema-driven decoder of login_server; protocol
infringements of the client (wrong access_hash, no_webpage, missing clear_draft, ...) land in server.violations.

Model
  * one account (the logged in one). Boxes: "common" (users + basic groups, ids global, one pts) and one box per channel
    (ids and pts per channel).
  * every state change goes through srv.* helpers that also push the matching Updates to the live connection(s).
  * faults (srv.add_fault) work as in login_server; extra stage 'chat' actions: ('silent',) = request is dropped without
    answer, ('deliver_silent',) = the request takes effect but is never answered (the classic timeout after delivery).
"""
import os
import sys
import re
import time
import random
import struct

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import mtproto_server as ms  # noqa: E402
import login_server as ls  # noqa: E402
from login_server import RpcError, TLError  # noqa: E402

SILENT = '__SILENT__'


def utf16_len(s):
    if isinstance(s, bytes):
        s = s.decode('utf-8', 'replace')
    return len(s.encode('utf-16-le')) // 2



def jpeg_segments(d):
    """(markers seen, size (w, h) or (None, None), bytes after EOI) of a JPEG; markers is the list of segment markers before SOS."""
    marks, p, wh = [], 2, (None, None)
    if d[:2] != b'\xff\xd8':
        return marks, wh, -1
    while p + 2 <= len(d):
        if d[p] != 0xff:
            return marks, wh, -1
        m = d[p + 1]
        if m == 0xd9:
            return marks, wh, len(d) - (p + 2)
        if p + 4 > len(d):
            return marks, wh, -1
        ln = (d[p + 2] << 8) | d[p + 3]
        marks.append(m)
        if m in (0xc0, 0xc1, 0xc2):
            wh = ((d[p + 7] << 8) | d[p + 8], (d[p + 5] << 8) | d[p + 6])
        p += 2 + ln
        if m == 0xda:
            while p + 1 < len(d) and not (d[p] == 0xff and d[p + 1] not in (0, 0xff) and not 0xd0 <= d[p + 1] <= 0xd7):
                p += 1
    return marks, wh, -1


def jpeg_size(d):
    return jpeg_segments(d)[1]


def jpeg_has_metadata(d):
    marks, _, trail = jpeg_segments(d)
    return trail != 0 or any(0xe1 <= m <= 0xef or m == 0xfe for m in marks)


SHARED_FILTERS = ('inputMessagesFilterPhotoVideo', 'inputMessagesFilterDocument', 'inputMessagesFilterRoundVoice',
                  'inputMessagesFilterMusic', 'inputMessagesFilterUrl')


def shared_match(name, m):
    """Which messages the server returns for a filter (self-destructing ones included: the client must drop them)."""
    md = m.get('media') or {}
    kind = md.get('_')
    attrs = {a['_']: a for a in md.get('document', {}).get('attributes', [])}
    video, audio = attrs.get('documentAttributeVideo'), attrs.get('documentAttributeAudio')
    doc = kind == 'messageMediaDocument'
    voice = bool(audio and audio.get('voice'))
    rnd = bool(video and video.get('round_message'))
    if name == 'inputMessagesFilterPhotoVideo':
        return kind == 'messageMediaPhoto' or (doc and video is not None and not rnd and 'documentAttributeFilename' not in attrs)
    if name == 'inputMessagesFilterDocument':
        return doc and audio is None and 'documentAttributeSticker' not in attrs and (video is None or 'documentAttributeFilename' in attrs)
    if name == 'inputMessagesFilterRoundVoice':
        return doc and (voice or rnd)
    if name == 'inputMessagesFilterMusic':
        return doc and audio is not None and not voice
    return kind == 'messageMediaWebPage' or any(e['_'] in ('messageEntityUrl', 'messageEntityTextUrl') for e in m.get('entities', []))


class ChatConn(ls.Conn):
    def __init__(self, srv, sock, dc):
        ls.Conn.__init__(self, srv, sock, dc)
        self.sess = None
        self.cur_out = None
        self.after = []

    def run(self):
        try:
            ls.Conn.run(self)
        finally:
            with self.srv.lock:
                if self in self.srv.live:
                    self.srv.live.remove(self)

    def handle_top(self, salt, sess, mid, seq, body):
        self.sess = sess
        if self not in self.srv.live:
            self.srv.live.append(self)
        return ls.Conn.handle_top(self, salt, sess, mid, seq, body)

    def call(self, mid, body, out, st):
        self.cur_out, self.after = out, []
        r = ls.Conn.call(self, mid, body, out, st)
        out.extend(self.after)
        return r

    def rpc_err(self, out, mid, code, msg):
        if msg == SILENT:
            return
        ls.Conn.rpc_err(self, out, mid, code, msg)

    def queue_before(self, upd):
        self.cur_out.append((self.srv.schema.enc(('obj', 'Updates'), upd), True, 3))

    def queue_after(self, upd):
        self.after.append((self.srv.schema.enc(('obj', 'Updates'), upd), True, 3))

    def push(self, payload):
        self.send_enc(payload, self.sess, content=True, mod=3)

    # ------------------------------------------------------------------ dispatch
    def run_method(self, method, q):
        srv, key = self.srv, self.key
        if key.revoked and method != 'help.getConfig':
            raise RpcError(401, key.revoked)
        act = srv.take_fault('chat', self.dc, method)
        if act and act[0] == 'silent':
            raise RpcError(0, SILENT)
        for hook in srv.before.pop(method, []):   # events that happen just before the request is served
            upd = hook()
            if upd:
                self.queue_before(upd)
        res = ls.Conn.run_method(self, method, q)
        if act and act[0] == 'deliver_silent':
            raise RpcError(0, SILENT)
        for hook in srv.pre.pop(method, []):      # events that happen right after the request was served, but whose
            upd = hook()                          # updates reach the client BEFORE the answer
            if upd:
                self.queue_before(upd)
        return res

    def need_auth(self):
        if self.key.user_id is None:
            raise RpcError(401, 'AUTH_KEY_UNREGISTERED')

    def resolve(self, ip):
        """InputPeer -> ('user'|'chat'|'channel', id) with access_hash verification."""
        srv = self.srv
        t = ip['_']
        if t == 'inputPeerEmpty':
            return None
        if t == 'inputPeerSelf':
            return ('user', self.key.user_id)
        if t == 'inputPeerChat':
            if ip['chat_id'] not in srv.chats:
                raise RpcError(400, 'CHAT_ID_INVALID')
            return ('chat', ip['chat_id'])
        if t in ('inputPeerUser', 'inputPeerChannel'):
            kind = 'user' if t == 'inputPeerUser' else 'channel'
            pid = ip['user_id' if kind == 'user' else 'channel_id']
            table = srv.users if kind == 'user' else srv.channels
            rec = table.get(pid)
            if rec is None or rec.get('access_hash') != ip['access_hash']:
                srv.violation('%s with a wrong access_hash for %s %s' % (t, kind, pid))
                raise RpcError(400, 'PEER_ID_INVALID')
            return (kind, pid)
        srv.violation('unexpected InputPeer %s' % t)
        raise RpcError(400, 'PEER_ID_INVALID')

    def resolve_channel(self, ic):
        if ic['_'] != 'inputChannel':
            raise RpcError(400, 'CHANNEL_INVALID')
        rec = self.srv.channels.get(ic['channel_id'])
        if rec is None or rec.get('access_hash') != ic['access_hash']:
            self.srv.violation('inputChannel with a wrong access_hash for %s' % ic['channel_id'])
            raise RpcError(400, 'CHANNEL_INVALID')
        return ('channel', ic['channel_id'])

    # ------------------------------------------------------------------ methods
    def m_updates_getState(self, q):
        self.need_auth()
        return self.srv.state_obj()

    def m_account_getNotifySettings(self, q):
        self.need_auth()
        cls = {'inputNotifyUsers': 'users', 'inputNotifyChats': 'chats', 'inputNotifyBroadcasts': 'broadcasts'}.get(q['peer']['_'])
        if cls is None:
            raise RpcError(400, 'PEER_ID_INVALID')
        self.srv.notify_calls.append(cls)
        o = {'_': 'peerNotifySettings'}
        if self.srv.defaults.get(cls):
            o['mute_until'] = self.srv.defaults[cls]
        return o

    def m_messages_getDialogs(self, q):
        self.need_auth()
        srv = self.srv
        folder = q.get('folder_id') or 0
        if folder not in (0, 1):
            raise RpcError(400, 'FOLDER_ID_INVALID')
        srv.getdialogs_folders.append(folder)
        if q['hash'] != 0:
            srv.violation('getDialogs hash != 0')
        if not 1 <= q['limit'] <= 100:
            raise RpcError(400, 'LIMIT_INVALID')
        offp = self.resolve(q['offset_peer'])
        keys = srv.dialog_order(exclude_pinned=bool(q.get('exclude_pinned')), offset_date=q['offset_date'],
                                offset_id=q['offset_id'], offset_peer=offp, folder=folder)
        total = len(keys)
        keys = keys[:q['limit']]
        res = srv.dialogs_obj(keys, total, folder_entry=(folder == 0 and q['offset_date'] == 0 and not q.get('exclude_pinned')))
        return res

    def m_folders_editPeerFolders(self, q):
        self.need_auth()
        srv = self.srv
        moved = []
        for fp in q['folder_peers']:
            if fp['_'] != 'inputFolderPeer':
                srv.violation('editPeerFolders: %s' % fp['_'])
                continue
            if fp['folder_id'] not in (0, 1):
                raise RpcError(400, 'FOLDER_ID_INVALID')
            key = self.resolve(fp['peer'])
            if key not in srv.dialogs:
                raise RpcError(400, 'PEER_ID_INVALID')
            srv.folder_calls.append((key, fp['folder_id']))
            if srv.folder_error:
                raise RpcError(400, srv.folder_error)
            srv.dialogs[key]['folder'] = fp['folder_id']
            if fp['folder_id']:
                srv.dialogs[key]['pinned'] = False         # archiving unpins, like the real server
            moved.append((key, fp['folder_id']))
        srv.pts += 1
        u = srv.folder_update(moved)
        return srv.wrap_updates([u], [k for k, _ in moved])

    def m_account_getReactionsNotifySettings(self, q):
        self.need_auth()
        srv = self.srv
        o = {'_': 'reactionsNotifySettings', 'sound': {'_': srv.__dict__.get('rx_sound', 'notificationSoundDefault')},
             'show_previews': srv.__dict__.get('rx_previews', True)}
        who = srv.__dict__.get('rx_from', 'All')
        if who:
            o['messages_notify_from'] = {'_': 'reactionNotificationsFrom' + who}
        o.update(srv.__dict__.get('rx_other', {}))
        return o

    def m_account_setReactionsNotifySettings(self, q):
        self.need_auth()
        srv, st = self.srv, q['settings']
        who = st.get('messages_notify_from')
        srv.rx_from = who['_'].replace('reactionNotificationsFrom', '') if who else None
        srv.rx_sent = st
        return self.m_account_getReactionsNotifySettings(q)

    def m_messages_getPeerDialogs(self, q):
        self.need_auth()
        srv = self.srv
        keys = []
        for dp in q['peers']:
            if dp['_'] != 'inputDialogPeer':
                srv.violation('getPeerDialogs: %s' % dp['_'])
                continue
            k = self.resolve(dp['peer'])
            if k in srv.dialogs:
                keys.append(k)
        res = srv.dialogs_obj(keys, None)
        res['_'] = 'messages.peerDialogs'
        res.pop('count', None)
        res['state'] = srv.state_obj()
        return res

    def m_messages_getHistory(self, q):
        self.need_auth()
        srv = self.srv
        key = self.resolve(q['peer'])
        if key is None:
            raise RpcError(400, 'PEER_ID_INVALID')
        if q['hash'] != 0 or q['add_offset'] > 0 or q['max_id'] != 0 or q['min_id'] != 0 or q['offset_date'] != 0:
            srv.violation('getHistory with unexpected paging fields %r' % {k: q[k] for k in
                          ('hash', 'add_offset', 'max_id', 'min_id', 'offset_date')})
        if not 1 <= q['limit'] <= 100:
            raise RpcError(400, 'LIMIT_INVALID')
        msgs = sorted(srv.msgs.get(key, []), key=lambda m: -m['id'])
        at = len([m for m in msgs if q['offset_id'] and m['id'] >= q['offset_id']])
        # a negative add_offset starts that many messages newer than offset_id (core.telegram.org/api/offsets)
        start = at + q['add_offset']
        page = msgs[max(start, 0):max(start + q['limit'], 0)]
        return srv.history_obj(key, page, len(msgs) - (at if q['add_offset'] == 0 else 0))

    def m_messages_search(self, q):
        self.need_auth()
        srv = self.srv
        if q['filter']['_'] == 'inputMessagesFilterEmpty':
            key = self.resolve(q['peer'])
            return self.text_search(q, [key], 'search')
        if q['filter']['_'] == 'inputMessagesFilterPinned':
            key = self.resolve(q['peer'])
            srv.pin_searches.append(key)
            found = sorted((m for m in srv.msgs.get(key, []) if m.get('pinned')), key=lambda m: -m['id'])
            return srv.history_obj(key, found[:q['limit']], len(found))
        if q['filter']['_'] in SHARED_FILTERS:
            return self.shared_search(q)
        if q['peer']['_'] != 'inputPeerEmpty' or q['filter']['_'] != 'inputMessagesFilterPhoneCalls':
            srv.violation('search: only the phone-call and shared media filters are modelled')
        if not 1 <= q['limit'] <= 100:
            raise RpcError(400, 'LIMIT_INVALID')
        found, keys = [], []
        for key, lst in srv.msgs.items():
            for m in lst:
                if m.get('action', {}).get('_') == 'messageActionPhoneCall' and (q['offset_id'] == 0 or m['id'] < q['offset_id']):
                    found.append(m)
                    keys.append(key)
        found.sort(key=lambda m: -m['id'])
        page = found[:q['limit']]
        users, chats = srv.entities(list(set(keys)), extra_users=[srv.me] if srv.me else [])
        users = list({u['id']: u for u in users}.values())
        if len(found) > len(page):
            return {'_': 'messages.messagesSlice', 'count': len(found), 'messages': page, 'topics': [], 'chats': chats, 'users': users}
        return {'_': 'messages.messages', 'messages': page, 'topics': [], 'chats': chats, 'users': users}

    def shared_search(self, q):
        """messages.search in one chat with a media filter (core.telegram.org/method/messages.search, /api/offsets)."""
        srv = self.srv
        key = self.resolve(q['peer'])
        if key is None:
            raise RpcError(400, 'PEER_ID_INVALID')
        if q['q'] not in ('', b'') or any(q[k] for k in ('min_date', 'max_date', 'add_offset', 'max_id', 'min_id', 'hash')):
            srv.violation('shared search with unexpected fields %r' % q)
        if not 1 <= q['limit'] <= 100:
            raise RpcError(400, 'LIMIT_INVALID')
        name = q['filter']['_']
        srv.search_calls.append((key, name, q['offset_id']))
        if srv.search_error:
            raise RpcError(400, srv.search_error)
        found = [m for m in srv.msgs.get(key, []) if shared_match(name, m)]
        total = len(found)
        found = sorted((m for m in found if q['offset_id'] == 0 or m['id'] < q['offset_id']), key=lambda m: -m['id'])
        page = found[:min(q['limit'], srv.search_page)]
        res = srv.history_obj(key, page, total)
        if total > len(page) and res['_'] == 'messages.messages':
            res = dict(res, _='messages.messagesSlice', count=total)
        return res

    def m_messages_getSearchCounters(self, q):
        self.need_auth()
        srv = self.srv
        key = self.resolve(q['peer'])
        if key is None:
            raise RpcError(400, 'PEER_ID_INVALID')
        srv.counter_calls.append(key)
        if srv.search_error:
            raise RpcError(400, srv.search_error)
        return [{'_': 'messages.searchCounter', 'filter': f,
                 'count': len([m for m in srv.msgs.get(key, []) if shared_match(f['_'], m)])} for f in q['filters']]

    def m_messages_readHistory(self, q):
        self.need_auth()
        srv = self.srv
        key = self.resolve(q['peer'])
        if key is None or key[0] == 'channel':
            raise RpcError(400, 'PEER_ID_INVALID')
        d = srv.dialogs.get(key)
        if d is None:
            raise RpcError(400, 'PEER_ID_INVALID')
        d['read_in'] = max(d['read_in'], q['max_id'])
        srv.pts += 1
        srv.read_calls.append((key, q['max_id']))
        return {'_': 'messages.affectedMessages', 'pts': srv.pts, 'pts_count': 1}

    def m_channels_readHistory(self, q):
        self.need_auth()
        srv = self.srv
        key = self.resolve_channel(q['channel'])
        d = srv.dialogs.get(key)
        if d is None:
            raise RpcError(400, 'CHANNEL_INVALID')
        d['read_in'] = max(d['read_in'], q['max_id'])
        srv.read_calls.append((key, q['max_id']))
        return True

    def text_search(self, q, keys, method):
        srv = self.srv
        srv.text_searches.append((method, q['q'], q['offset_id']))
        if srv.text_search_error:
            raise RpcError(420 if srv.text_search_error.startswith('FLOOD') else 400, srv.text_search_error)
        if not 1 <= q['limit'] <= 100:
            raise RpcError(400, 'LIMIT_INVALID')
        word = q['q'].lower()
        found = [(m, k) for k in keys for m in srv.msgs.get(k, []) if m['_'] == 'message' and word in m['message'].lower()]
        found.sort(key=lambda x: (-x[0]['date'], -x[0]['id']))
        total = len(found)
        if q['offset_id']:
            at = next((i for i, x in enumerate(found) if x[0]['id'] == q['offset_id']), None)
            found = found[at + 1:] if at is not None else []
        page = found[:min(q['limit'], srv.search_page)]
        users, chats = srv.entities(list({k for _, k in page}), extra_users=[srv.me] if srv.me else [])
        users = list({u['id']: u for u in users}.values())
        res = {'_': 'messages.messages', 'messages': [m for m, _ in page], 'topics': [], 'chats': chats, 'users': users}
        if len(found) > len(page):
            res.update(_='messages.messagesSlice', count=total)
            if method == 'searchGlobal':
                res['next_rate'] = page[-1][0]['date']
        return res

    def m_messages_searchGlobal(self, q):
        self.need_auth()
        if q['filter']['_'] != 'inputMessagesFilterEmpty' or (q['offset_id'] and not q['offset_rate']):
            self.srv.violation('searchGlobal: unexpected filter or paging %r' % q)
        return self.text_search(q, list(self.srv.dialogs), 'searchGlobal')

    def dialog_peer_key(self, p):
        if p['_'] != 'inputDialogPeer':
            self.srv.violation('dialog peer expected, got %s' % p['_'])
        key = self.resolve(p['peer'])
        if key not in self.srv.dialogs:
            raise RpcError(400, 'PEER_ID_INVALID')
        return key

    def m_messages_toggleDialogPin(self, q):
        self.need_auth()
        srv = self.srv
        key = self.dialog_peer_key(q['peer'])
        on = bool(q.get('pinned'))
        folder = srv.dialogs[key]['folder']
        have = sum(1 for d in srv.dialogs.values() if d['pinned'] and d['folder'] == folder)
        if on and have >= srv.pin_cap:
            raise RpcError(400, 'PINNED_DIALOGS_TOO_MUCH')
        srv.pin_log.append((key, on))
        srv.pin(key, on)
        srv.dialogs[key]['pin_order'] = -srv.dialogs[key]['pin_order']       # a fresh pin goes on top
        return True

    def m_messages_markDialogUnread(self, q):
        self.need_auth()
        srv = self.srv
        key = self.dialog_peer_key(q['peer'])
        srv.dialogs[key]['unread_mark'] = bool(q.get('unread'))
        srv.mark_log.append((key, bool(q.get('unread'))))
        return True

    def m_messages_updatePinnedMessage(self, q):
        self.need_auth()
        srv = self.srv
        key = self.resolve(q['peer'])
        if srv.pin_error:
            raise RpcError(400, srv.pin_error)
        srv.pinmsg_log.append((key, q['id'], bool(q.get('unpin')), bool(q.get('silent'))))
        return srv.pin_message(key, q['id'], not q.get('unpin'), silent=bool(q.get('silent')), push=False)

    def m_messages_saveDraft(self, q):
        self.need_auth()
        srv = self.srv
        key = self.resolve(q['peer'])
        for bad in ('no_webpage', 'entities', 'media', 'effect'):
            if q.get(bad) is not None:
                srv.violation('saveDraft: unexpected field %s' % bad)
        r = q.get('reply_to')
        reply = r['reply_to_msg_id'] if r else 0
        if srv.draft_error:
            raise RpcError(400, srv.draft_error)
        srv.draft_log.append((key, q['message'], reply))
        if q['message'] or reply:
            srv.drafts[key] = (q['message'], reply, int(time.time()))
        else:
            srv.drafts.pop(key, None)
        return True

    def m_messages_setTyping(self, q):
        self.need_auth()
        srv = self.srv
        key = self.resolve(q['peer'])
        if key is None or key == ('user', srv.me):
            srv.violation('setTyping: bad peer')
        if key in srv.readonly:
            srv.violation('setTyping where we cannot write')
        srv.typing_log.append((key, q['action']['_']))
        return True

    def m_messages_sendMessage(self, q):
        self.need_auth()
        srv = self.srv
        for bad in ('no_webpage', 'schedule_date', 'send_as', 'reply_markup', 'silent'):
            if q.get(bad) is not None:
                srv.violation('sendMessage: unexpected field %s' % bad)
        if not q.get('clear_draft'):
            srv.violation('sendMessage: clear_draft not set')
        key = self.resolve(q['peer'])
        if key is None:
            raise RpcError(400, 'PEER_ID_INVALID')
        srv.sent_random_ids.append(q['random_id'])
        text = q['message']
        if not text:
            raise RpcError(400, 'MESSAGE_EMPTY')
        if utf16_len(text) > 4096:
            raise RpcError(400, 'MESSAGE_TOO_LONG')
        if text != text.strip():
            srv.violation('sendMessage: text not trimmed %r' % text[:20])
        if (key not in srv.dialogs and key not in srv.msgs) and key != ('user', self.key.user_id):
            pass
        if key in srv.readonly:
            raise RpcError(403, srv.readonly[key])
        rid = q['random_id']
        if rid in srv.random_seen:
            raise RpcError(500, 'RANDOM_ID_DUPLICATE')
        rh = self.reply_header(key, q)
        srv.random_seen[rid] = None
        ents = self.check_entities('sendMessage', q, text)
        m = srv.add_message(key, text, out=True, push=False, date=int(time.time()), extra={'reply_to': rh} if rh else None)
        if ents:
            m['entities'] = ents
        srv.random_seen[rid] = (key, m['id'])
        upd = srv.update_for_message(key, m)
        pts, cnt = upd['pts'], upd['pts_count']
        style = srv.sent_style if srv.sent_style else ('short' if key[0] == 'user' else 'updates')
        if style == 'short':
            result = {'_': 'updateShortSentMessage', 'out': True, 'id': m['id'], 'pts': pts, 'pts_count': cnt,
                      'date': m['date']}
            if ents:
                result['entities'] = ents
        else:
            result = srv.wrap_updates([{'_': 'updateMessageID', 'id': m['id'], 'random_id': rid}, upd], [key])
        if srv.echo:
            echo = srv.wrap_updates([{'_': 'updateMessageID', 'id': m['id'], 'random_id': rid}, upd], [key])
            (self.queue_before if srv.echo == 'before' else self.queue_after)(echo)
        return result

    def reply_header(self, key, q):
        """messageReplyHeader for the inputReplyToMessage of a send, or None. The original must exist in the same chat (the real
        server answers MESSAGE_ID_INVALID for a deleted one); anything but a plain reply_to_msg_id is a violation: the client
        has no business sending quotes, topics or other chats."""
        r = q.get('reply_to')
        if r is None:
            return None
        srv = self.srv
        if r['_'] != 'inputReplyToMessage':
            srv.violation('send: reply_to %s' % r['_'])
            raise RpcError(400, 'REPLY_TO_INVALID')
        extra = [k for k in r if k not in ('_', 'flags', 'reply_to_msg_id') and r[k] not in (None, False, [], b'')]
        if extra:
            srv.violation('send: reply_to fields %s' % extra)
        if self.find_msg(key, r['reply_to_msg_id']) is None:
            raise RpcError(400, 'MESSAGE_ID_INVALID')
        srv.reply_log.append((key, r['reply_to_msg_id']))
        return {'_': 'messageReplyHeader', 'reply_to_msg_id': r['reply_to_msg_id']}

    # ------------------------------------------------------------------ message actions (edit, delete, forward)
    def find_msg(self, key, mid):
        for m in self.srv.msgs.get(key, []):
            if m['id'] == mid:
                return m
        return None

    def check_peer_write(self, key):
        srv = self.srv
        if key in srv.readonly:
            raise RpcError(403, srv.readonly[key])
        if key[0] == 'user' and key[1] in srv.blocked:
            raise RpcError(400, 'USER_IS_BLOCKED')

    def check_entities(self, what, q, text):
        """The entities of a request, as stored: inside the text (UTF-16 units), never empty, only kinds a client may send."""
        ents = q.get('entities')
        if ents is None:
            return []
        n = len((text or '').encode('utf-16-le')) // 2
        ok = ('messageEntityBold', 'messageEntityItalic', 'messageEntityUnderline', 'messageEntityStrike', 'messageEntityCode',
              'messageEntityPre', 'messageEntityBlockquote', 'messageEntitySpoiler', 'messageEntityTextUrl',
              'messageEntityCustomEmoji', 'messageEntityFormattedDate', 'inputMessageEntityMentionName')
        out = []
        for e in ents:
            if e['_'] not in ok or e['offset'] < 0 or e['length'] <= 0 or e['offset'] + e['length'] > n:
                self.srv.violation('%s: bad entity %r' % (what, e))
            if e['_'] == 'inputMessageEntityMentionName':
                e = {'_': 'messageEntityMentionName', 'offset': e['offset'], 'length': e['length'],
                     'user_id': e['user_id'].get('user_id', 0)}
            out.append(e)
        return out

    def m_messages_editMessage(self, q):
        self.need_auth()
        srv = self.srv
        for bad in ('media', 'reply_markup', 'schedule_date', 'no_webpage', 'invert_media'):
            if q.get(bad) is not None:
                srv.violation('editMessage: unexpected field %s' % bad)
        key = self.resolve(q['peer'])
        if key is None:
            raise RpcError(400, 'PEER_ID_INVALID')
        text = q.get('message')
        srv.edit_calls.append((key, q['id'], text))
        m = self.find_msg(key, q['id'])
        if m is None or m['_'] != 'message':
            raise RpcError(400, 'MESSAGE_ID_INVALID')
        self.check_peer_write(key)
        if not (m.get('out') or (key == ('user', self.key.user_id))) or m.get('fwd_from'):
            raise RpcError(403, 'MESSAGE_AUTHOR_REQUIRED')
        limit = srv.config(self.dc)['edit_time_limit']
        if key != ('user', self.key.user_id) and not (key[0] == 'channel' and srv.channels[key[1]]['broadcast']) \
                and int(time.time()) - m['date'] > limit:
            raise RpcError(400, 'MESSAGE_EDIT_TIME_EXPIRED')
        if text is None or text == '':
            if m.get('media'):
                text = ''
            else:
                raise RpcError(400, 'MESSAGE_EMPTY')
        if text == m['message']:
            raise RpcError(400, 'MESSAGE_NOT_MODIFIED')
        if srv.edit_error:
            raise RpcError(400, srv.edit_error)
        m['message'] = text
        m.pop('entities', None)                 # an edit without entities drops the formatting
        ents = self.check_entities('editMessage', q, text)
        if ents:
            m['entities'] = ents
        m['edit_date'] = int(time.time())
        if key[0] == 'channel':
            srv.chpts[key[1]] += 1
        else:
            srv.pts += 1
        return srv.wrap_updates([srv.update_for_message(key, m, edit=True)], [key])

    def affected(self, key, n):
        srv = self.srv
        if key is not None and key[0] == 'channel':
            srv.chpts[key[1]] += n
            return {'_': 'messages.affectedMessages', 'pts': srv.chpts[key[1]], 'pts_count': n}
        srv.pts += n
        return {'_': 'messages.affectedMessages', 'pts': srv.pts, 'pts_count': n}

    def m_messages_deleteMessages(self, q):
        self.need_auth()
        srv = self.srv
        ids = list(q['id'])
        revoke = bool(q.get('revoke'))
        srv.delete_calls.append(('messages.deleteMessages', ids, revoke))
        if not 1 <= len(ids) <= 100:
            raise RpcError(400, 'MESSAGE_ID_INVALID')
        if srv.delete_error:
            raise RpcError(400, srv.delete_error)
        found = []
        for key, lst in srv.msgs.items():
            if key[0] == 'channel':
                continue
            for m in lst:
                if m['id'] in ids:
                    found.append((key, m))
        lim = srv.config(self.dc)
        for key, m in found:
            if not revoke:
                continue
            age = int(time.time()) - m['date']
            if key[0] == 'user':
                mine = bool(m.get('out')) or key == ('user', self.key.user_id)
                if not (mine or lim['revoke_pm_inbox']) or age > lim['revoke_pm_time_limit']:
                    raise RpcError(400, 'MESSAGE_DELETE_FORBIDDEN')
            else:
                c = srv.chats[key[1]]
                admin = c.get('creator') or (c.get('admin_rights') or {}).get('delete_messages')
                if not (admin or (m.get('out') and age <= lim['revoke_time_limit'])):
                    raise RpcError(403, 'MESSAGE_DELETE_FORBIDDEN')
        for key, m in found:
            srv.msgs[key].remove(m)
        srv.deleted_for[('revoke' if revoke else 'me')].extend(m['id'] for k, m in found)
        return self.affected(None, len(found))

    def m_channels_deleteMessages(self, q):
        self.need_auth()
        srv = self.srv
        key = self.resolve_channel(q['channel'])
        ids = list(q['id'])
        srv.delete_calls.append(('channels.deleteMessages', ids, True))
        if srv.delete_error:
            raise RpcError(400, srv.delete_error)
        ch = srv.channels[key[1]]
        admin = ch.get('creator') or (ch.get('admin_rights') or {}).get('delete_messages')
        found = [m for m in srv.msgs.get(key, []) if m['id'] in ids]
        for m in found:
            if not (admin or (m.get('out') and not ch['broadcast'])):
                raise RpcError(403, 'MESSAGE_DELETE_FORBIDDEN')
        for m in found:
            srv.msgs[key].remove(m)
        srv.deleted_for['revoke'].extend(m['id'] for m in found)
        return self.affected(key, len(found))

    def m_messages_forwardMessages(self, q):
        self.need_auth()
        srv = self.srv
        for bad in ('drop_author', 'drop_media_captions', 'silent', 'schedule_date', 'send_as', 'top_msg_id'):
            if q.get(bad):
                srv.violation('forwardMessages: unexpected field %s' % bad)
        src = self.resolve(q['from_peer'])
        dst = self.resolve(q['to_peer'])
        ids, rids = list(q['id']), list(q['random_id'])
        srv.fwd_calls.append((src, ids, dst, rids))
        if len(ids) != len(rids) or not 1 <= len(ids) <= 100:
            raise RpcError(400, 'MESSAGE_ID_INVALID')
        if len(set(rids)) != len(rids) or 0 in rids:
            srv.violation('forwardMessages: random_ids not unique / zero')
        if srv.fwd_error:
            raise RpcError(400, srv.fwd_error)
        srcm = []
        for mid in ids:
            m = self.find_msg(src, mid)
            if m is None:
                raise RpcError(400, 'MESSAGE_ID_INVALID')
            srcm.append(m)
        noforw = (src[0] == 'chat' and srv.chats[src[1]].get('noforwards')) or \
                 (src[0] == 'channel' and srv.channels[src[1]].get('noforwards'))
        if noforw or any(m.get('noforwards') for m in srcm):
            raise RpcError(400, 'CHAT_FORWARDS_RESTRICTED')
        self.check_peer_write(dst)
        if any(r in srv.random_seen for r in rids):
            raise RpcError(500, 'RANDOM_ID_DUPLICATE')
        upds, new = [], []
        for m, rid in zip(srcm, rids):
            hdr = {'_': 'messageFwdHeader', 'date': m['date']}
            f = m.get('from_id') or m['peer_id']
            if m['_'] == 'message' and srv.hidden_origin.get((src, m['id'])):
                hdr['from_name'] = srv.hidden_origin[(src, m['id'])]
            else:
                hdr['from_id'] = f
                if src[0] == 'channel':
                    hdr['channel_post'] = m['id']
            nm = srv.add_message(dst, m.get('message', ''), out=True, push=False, date=int(time.time()),
                                 media=m.get('media'), extra={'fwd_from': hdr})
            srv.random_seen[rid] = (dst, nm['id'])
            upds.append({'_': 'updateMessageID', 'id': nm['id'], 'random_id': rid})
            upds.append(srv.update_for_message(dst, nm))
            new.append(nm)
        return srv.wrap_updates(upds, [dst, src])

    # ------------------------------------------------------------------ profiles
    def notify_tl(self, key):
        o = {'_': 'peerNotifySettings'}
        mu = self.srv.mute_until.get(key, 0)
        if key in self.srv.mute_until:
            o['mute_until'] = mu
        return o

    def m_users_getFullUser(self, q):
        self.need_auth()
        srv = self.srv
        uid = self.resolve_user(q['id'])
        srv.profile_calls.append(('getFullUser', uid))
        if srv.profile_error:
            raise RpcError(400, srv.profile_error)
        u = srv.users[uid]
        full = {'_': 'userFull', 'id': uid, 'settings': {'_': 'peerSettings'}, 'notify_settings': self.notify_tl(('user', uid)),
                'common_chats_count': u.get('common', 0)}
        if u.get('about') is not None:
            full['about'] = u['about']
        if u.get('blocked') or uid in srv.blocked:
            full['blocked'] = True
        pl = srv.user_photos.get(uid)
        if pl:
            full['profile_photo'] = srv.photo_tl(pl[0])
        users, chats = srv.entities([('user', uid)])
        return {'_': 'users.userFull', 'full_user': full, 'chats': chats, 'users': users}

    def m_messages_getFullChat(self, q):
        self.need_auth()
        srv = self.srv
        cid = q['chat_id']
        srv.profile_calls.append(('getFullChat', cid))
        if cid not in srv.chats:
            raise RpcError(400, 'CHAT_ID_INVALID')
        if srv.profile_error:
            raise RpcError(400, srv.profile_error)
        c = srv.chats[cid]
        parts = [{'_': 'chatParticipant', 'user_id': 1000 + i, 'inviter_id': 1000, 'date': 1600000000}
                 for i in range(c['participants'])]
        full = {'_': 'chatFull', 'id': cid, 'about': c.get('about', ''), 'participants': {
            '_': 'chatParticipants', 'chat_id': cid, 'participants': parts, 'version': 1},
            'notify_settings': self.notify_tl(('chat', cid))}
        if c.get('reactions') is not None:
            full['available_reactions'] = ({'_': 'chatReactionsAll'} if c['reactions'] == 'all' else
                {'_': 'chatReactionsSome', 'reactions': [{'_': 'reactionEmoji', 'emoticon': e} for e in c['reactions']]})
        if c.get('photo_obj'):
            full['chat_photo'] = srv.photo_tl(c['photo_obj'])
        if c.get('invite'):
            full['exported_invite'] = {'_': 'chatInviteExported', 'link': c['invite'], 'admin_id': 1, 'date': 1600000000}
            if c.get('invite_revoked'):
                full['exported_invite']['revoked'] = True
        users, chats = srv.entities([('chat', cid)], extra_users=c.get('member_ids', ()))
        return {'_': 'messages.chatFull', 'full_chat': full, 'chats': chats, 'users': users}

    def m_help_getAppConfig(self, q):
        self.need_auth()
        srv = self.srv
        srv.seen_calls.append(('getAppConfig', q['hash']))
        vals = [{'_': 'jsonObjectValue', 'key': k, 'value': {'_': 'jsonNumber', 'value': float(v)}}
                for k, v in sorted(srv.app_config.items())]
        vals.append({'_': 'jsonObjectValue', 'key': 'other', 'value': {'_': 'jsonString', 'value': 'x'}})
        return {'_': 'help.appConfig', 'hash': 1, 'config': {'_': 'jsonObject', 'value': vals}}

    def m_messages_getMessageReadParticipants(self, q):
        self.need_auth()
        srv = self.srv
        key = self.resolve(q['peer'])
        srv.seen_calls.append(('readers', key, q['msg_id']))
        if key[0] == 'user' or (key[0] == 'channel' and srv.channels[key[1]].get('broadcast')):
            srv.violation('getMessageReadParticipants outside a group: %r' % (key,))
        if srv.seen_error:
            raise RpcError(400, srv.seen_error)
        return [{'_': 'readParticipantDate', 'user_id': u, 'date': d} for u, d in srv.readers.get((key, q['msg_id']), [])]

    def m_messages_getOutboxReadDate(self, q):
        self.need_auth()
        srv = self.srv
        key = self.resolve(q['peer'])
        srv.seen_calls.append(('readDate', key, q['msg_id']))
        if key[0] != 'user':
            srv.violation('getOutboxReadDate outside a private chat: %r' % (key,))
        if srv.seen_error:
            raise RpcError(403 if 'PRIVACY' in srv.seen_error else 400, srv.seen_error)
        return {'_': 'outboxReadDate', 'date': srv.readers[(key, q['msg_id'])][0][1]}

    def m_channels_getParticipants(self, q):
        self.need_auth()
        srv = self.srv
        key = self.resolve_channel(q['channel'])
        srv.seen_calls.append(('getParticipants', key[1], q['filter']['_'], q['limit']))
        ids = srv.channels[key[1]].get('member_ids', [])
        users, chats = srv.entities([key], extra_users=ids)
        return {'_': 'channels.channelParticipants', 'count': len(ids),
                'participants': [{'_': 'channelParticipant', 'user_id': u, 'date': 1600000000} for u in ids],
                'chats': chats, 'users': users}

    def m_channels_getFullChannel(self, q):
        self.need_auth()
        srv = self.srv
        key = self.resolve_channel(q['channel'])
        srv.profile_calls.append(('getFullChannel', key[1]))
        if srv.profile_error:
            raise RpcError(400, srv.profile_error)
        c = srv.channels[key[1]]
        full = {'_': 'channelFull', 'id': key[1], 'about': c.get('about', ''), 'read_inbox_max_id': 0, 'read_outbox_max_id': 0,
                'unread_count': 0, 'chat_photo': srv.photo_tl(c['photo_obj']) if c.get('photo_obj') else
                {'_': 'photoEmpty', 'id': 0}, 'notify_settings': self.notify_tl(key), 'bot_info': [],
                'pts': srv.chpts[key[1]]}
        if c.get('reactions') is not None:
            full['available_reactions'] = ({'_': 'chatReactionsAll'} if c['reactions'] == 'all' else
                {'_': 'chatReactionsSome', 'reactions': [{'_': 'reactionEmoji', 'emoticon': e} for e in c['reactions']]})
        if c.get('members') is not None:
            full['participants_count'] = c['members']
        if c.get('online'):
            full['online_count'] = c['online']
        if c.get('invite'):
            full['exported_invite'] = {'_': 'chatInviteExported', 'link': c['invite'], 'admin_id': 1, 'date': 1600000000}
        users, chats = srv.entities([key])
        return {'_': 'messages.chatFull', 'full_chat': full, 'chats': chats, 'users': users}

    def m_photos_getUserPhotos(self, q):
        self.need_auth()
        srv = self.srv
        uid = self.resolve_user(q['user_id'])
        srv.photo_calls.append((uid, q['offset'], q['limit']))
        if q['max_id'] != 0 or not 1 <= q['limit'] <= 100 or q['offset'] < 0:
            srv.violation('getUserPhotos: odd paging %r' % ((q['offset'], q['max_id'], q['limit']),))
        lst = srv.user_photos.get(uid, [])
        page = lst[q['offset']:q['offset'] + q['limit']]
        users, chats = srv.entities([('user', uid)])
        tl = [srv.photo_tl(p) for p in page]
        if srv.photos_plain or len(lst) <= len(page) and q['offset'] == 0:
            return {'_': 'photos.photos', 'photos': tl, 'users': users}
        return {'_': 'photos.photosSlice', 'count': len(lst), 'photos': tl, 'users': users}

    def m_account_updateNotifySettings(self, q):
        self.need_auth()
        srv = self.srv
        np_ = q['peer']
        if np_['_'] != 'inputNotifyPeer':
            raise RpcError(400, 'PEER_ID_INVALID')
        key = self.resolve(np_['peer'])
        st = q['settings']
        srv.mute_calls.append((key, st.get('mute_until')))
        if srv.mute_error:
            raise RpcError(400, srv.mute_error)
        if st.get('mute_until') is not None:
            srv.mute_until[key] = st['mute_until']
            if key in srv.dialogs:
                srv.dialogs[key]['mute_until'] = st['mute_until']
        return True


    # ------------------------------------------------------------------ media (photos, avatars, other DCs)
    def m_auth_exportAuthorization(self, q):
        self.need_auth()
        srv = self.srv
        dc = q['dc_id']
        if not 1 <= dc <= srv.N_DCS or dc == self.dc:
            raise RpcError(400, 'DC_ID_INVALID')
        tid = srv.rnd.randrange(1, 2 ** 62)
        srv.exports[tid] = (os.urandom(16), self.key.user_id, dc)
        return {'_': 'auth.exportedAuthorization', 'id': tid, 'bytes': srv.exports[tid][0]}

    def m_auth_importAuthorization(self, q):
        srv = self.srv
        ent = srv.exports.pop(q['id'], None)
        if ent is None or ent[0] != q['bytes'] or ent[2] != self.dc:
            raise RpcError(400, 'AUTH_BYTES_INVALID')
        self.key.user_id = ent[1]
        return {'_': 'auth.authorization', 'user': srv.user_tl(ent[1])}

    def m_messages_getMessages(self, q):
        self.need_auth()
        srv = self.srv
        want, found, keys = set(), [], []
        for im in q['id']:
            if im['_'] != 'inputMessageID':
                srv.violation('getMessages: %s' % im['_'])
                continue
            want.add(im['id'])
        for key, lst in srv.msgs.items():
            if key[0] == 'channel':
                continue
            for m in lst:
                if m['id'] in want:
                    found.append(m)
                    if key not in keys:
                        keys.append(key)
        srv.getmsg_calls.append(sorted(want))
        got = {m['id'] for m in found}
        found = found + [{'_': 'messageEmpty', 'id': i} for i in sorted(want - got)]      # a deleted message comes back empty
        users, chats = srv.entities(keys, extra_users=[srv.me] if srv.me else [])
        return {'_': 'messages.messages', 'messages': found, 'topics': [], 'chats': chats, 'users': users}

    def m_channels_getMessages(self, q):
        self.need_auth()
        srv = self.srv
        key = self.resolve_channel(q['channel'])
        want = {im['id'] for im in q['id']}
        found = [m for m in srv.msgs.get(key, []) if m['id'] in want]
        srv.getmsg_calls.append(sorted(want))
        found = found + [{'_': 'messageEmpty', 'id': i} for i in sorted(want - {m['id'] for m in found})]
        users, chats = srv.entities([key], extra_users=[srv.me] if srv.me else [])
        return {'_': 'messages.channelMessages', 'pts': srv.chpts[key[1]], 'count': len(found), 'messages': found,
                'topics': [], 'chats': chats, 'users': users}

    def m_upload_getFile(self, q):
        self.need_auth()
        srv = self.srv
        off, lim = q['offset'], q['limit']
        if q.get('cdn_supported'):
            srv.violation('getFile: cdn_supported must never be set')
        if not q.get('precise'):
            srv.violation('getFile: precise not set')
        if lim <= 0 or lim > 65536 or off < 0 or off % 1024 or lim % 1024 or off // 1048576 != (off + lim - 1) // 1048576:
            srv.violation('getFile: bad offset/limit %d/%d' % (off, lim))
            raise RpcError(400, 'LIMIT_INVALID' if lim % 1024 or lim <= 0 else 'OFFSET_INVALID')
        loc = q['location']
        if loc['_'] == 'inputPhotoFileLocation':
            ph = srv.photos.get(loc['id'])
            if ph is None or ph['access_hash'] != loc['access_hash']:
                raise RpcError(400, 'LOCATION_INVALID')
            if loc['file_reference'] != ph['ref']:
                raise RpcError(400, ph.get('ref_error', 'FILE_REFERENCE_EXPIRED'))
            sz = [x for x in ph['sizes'] if x['type'] == loc['thumb_size']]
            if not sz:
                raise RpcError(400, 'LOCATION_INVALID')
            data, dc, pid = sz[0]['data'], ph['dc'], ph['id']
        elif loc['_'] == 'inputDocumentFileLocation':
            doc = srv.docs.get(loc['id'])
            if doc is None or doc['access_hash'] != loc['access_hash']:
                raise RpcError(400, 'LOCATION_INVALID')
            if loc['thumb_size'] != '' and loc['thumb_size'] not in doc.get('thumbs', {}):
                srv.violation('getFile: document location with thumb_size %r' % loc['thumb_size'])
            if loc['file_reference'] != doc['ref']:
                raise RpcError(400, doc.get('ref_error', 'FILE_REFERENCE_EXPIRED'))
            data, dc, pid = (doc['thumbs'][loc['thumb_size']] if loc['thumb_size'] else doc['data']), doc['dc'], doc['id']
        elif loc['_'] == 'inputStickerSetThumb':
            s = [s for s in srv.stk_sets if s['id'] == loc['stickerset'].get('id') and s['access_hash'] == loc['stickerset'].get('access_hash')]
            if not s or s[0]['thumb'] is None or loc['thumb_version'] != 3:
                raise RpcError(400, 'LOCATION_INVALID')
            data, dc, pid = s[0]['thumb'], 2, s[0]['id']
        elif loc['_'] == 'inputPeerPhotoFileLocation':
            key = self.resolve(loc['peer'])
            av = srv.avatars.get(loc['photo_id'])
            if av is None or av['key'] != key:
                raise RpcError(400, 'LOCATION_INVALID')
            data = av['big'] if loc.get('big') else av['small']
            dc, pid = av['dc'], loc['photo_id']
        else:
            srv.violation('getFile: unexpected location %s' % loc['_'])
            raise RpcError(400, 'LOCATION_INVALID')
        if pid in srv.cdn:
            return {'_': 'upload.fileCdnRedirect', 'dc_id': 4, 'file_token': b'tok', 'encryption_key': b'k' * 32,
                    'encryption_iv': b'i' * 16, 'file_hashes': []}
        if dc != self.dc:
            raise RpcError(303, 'FILE_MIGRATE_%d' % dc)
        srv.getfile_log.append((self.dc, pid, off, lim))
        chunk = data[off:off + lim]
        if srv.getfile_mutate:
            chunk = srv.getfile_mutate(self.dc, pid, off, lim, chunk)
        return {'_': 'upload.file', 'type': {'_': 'storage.fileJpeg'}, 'mtime': 1600000000, 'bytes': chunk}

    # ------------------------------------------------------------------ voice messages: upload, sendMedia, listened
    def _save_part(self, q, big):
        self.need_auth()
        srv = self.srv
        fid, part, data = q['file_id'], q['file_part'], q['bytes']
        srv.upload_log.append((self.dc, 'saveBigFilePart' if big else 'saveFilePart', fid, part))
        if part < 0 or part >= (4000 if big else 3000):
            raise RpcError(400, 'FILE_PART_INVALID')
        if len(data) == 0 or len(data) > 524288:
            raise RpcError(400, 'FILE_PART_SIZE_INVALID')
        up = srv.uploads.setdefault(fid, {'parts': {}, 'big': big, 'total': q.get('file_total_parts'), 'dc': self.dc})
        if up['big'] != big or (big and up['total'] != q['file_total_parts']):
            srv.violation('upload: file %d mixes big/small or total parts' % fid)
            raise RpcError(400, 'FILE_PART_INVALID')
        up['parts'][part] = data
        return True

    def m_upload_saveFilePart(self, q):
        return self._save_part(q, False)

    def m_upload_saveBigFilePart(self, q):
        return self._save_part(q, True)

    def m_messages_sendMedia(self, q):
        self.need_auth()
        srv = self.srv
        for bad in ('schedule_date', 'send_as', 'reply_markup', 'silent', 'clear_draft', 'noforwards'):
            if q.get(bad) is not None:
                srv.violation('sendMedia: unexpected field %s' % bad)
        key = self.resolve(q['peer'])
        if key is None:
            raise RpcError(400, 'PEER_ID_INVALID')
        media, rid = q['media'], q['random_id']
        srv.sent_random_ids.append(rid)
        srv.media_ttls.append(media.get('ttl_seconds'))        # every request, refused ones too
        if srv.media_errors:
            raise RpcError(400, srv.media_errors.pop(0))
        if media['_'] == 'inputMediaDocument':
            return self._send_sticker(q, key, media, rid)
        photo = media['_'] == 'inputMediaUploadedPhoto'
        if media['_'] not in ('inputMediaUploadedDocument', 'inputMediaUploadedPhoto'):
            srv.violation('sendMedia: media %s' % media['_'])
            raise RpcError(400, 'MEDIA_INVALID')
        if photo:
            extra = [k for k in media if k not in ('_', 'file', 'flags', 'ttl_seconds') and media[k] not in (None, False, [], b'')]
            if extra:
                srv.violation('sendMedia: photo fields %s' % extra)
            if len(q['message'].encode() if isinstance(q['message'], str) else q['message']) > 4096:
                srv.violation('sendMedia: caption far too long')
        elif q['message'] != '' and media.get('mime_type') != 'video/mp4' and not media.get('force_file'):
            srv.violation('sendMedia: caption %r' % q['message'])
        as_file = bool(media.get('force_file'))
        video = not photo and not as_file and media['mime_type'] == 'video/mp4'
        f = media['file']
        up = srv.uploads.get(f['id'])
        if up is None:
            raise RpcError(400, 'FILE_ID_INVALID')
        if f['_'] == 'inputFileBig' and not up['big'] or f['_'] == 'inputFile' and up['big']:
            srv.violation('sendMedia: inputFile kind does not match the upload method')
        if f['_'] == 'inputFile' and f.get('md5_checksum') not in ('', b''):
            srv.violation('sendMedia: md5 for a normal upload')
        for i in range(f['parts']):
            if i not in up['parts']:
                raise RpcError(400, 'FILE_PART_%d_MISSING' % i)
        if len(up['parts']) != f['parts']:
            raise RpcError(400, 'FILE_PARTS_INVALID')
        sizes = [len(up['parts'][i]) for i in range(f['parts'])]
        if len(sizes) > 1 and (any(x != sizes[0] for x in sizes[:-1]) or sizes[-1] > sizes[0] or 524288 % sizes[0] or sizes[0] % 1024):
            srv.violation('upload: bad part sizes %r' % sizes[:4])
        if as_file:
            names = [a['file_name'] for a in media['attributes'] if a['_'] == 'documentAttributeFilename']
            if len(names) != 1 or not names[0] or any(ch in names[0] for ch in '/\\') or any(ord(ch) < 32 for ch in names[0]):
                srv.violation('sendMedia: file name %r' % names)
            if f['name'] != names[0]:
                srv.violation('sendMedia: the two names differ')
        elif video:
            va = [a for a in media['attributes'] if a['_'] == 'documentAttributeVideo']
            th = srv.uploads.get((media.get('thumb') or {}).get('id'))
            if len(va) != 1 or th is None or sorted(th['parts']) != [0]:
                srv.violation('sendMedia: video without its attribute or thumbnail')
                raise RpcError(400, 'MEDIA_INVALID')
            tj = th['parts'][0]
            if jpeg_size(tj)[0] is None or jpeg_has_metadata(tj):
                srv.violation('sendMedia: bad video thumbnail')
        elif not photo and not as_file:
            if media['mime_type'] != 'audio/ogg':
                srv.violation('sendMedia: mime %r' % media['mime_type'])
            attrs = media['attributes']
            aa = [a for a in attrs if a['_'] == 'documentAttributeAudio']
            if len(aa) != 1 or not aa[0].get('voice') or aa[0]['duration'] < 1 or len(aa[0].get('waveform') or b'') != 63:
                srv.violation('sendMedia: audio attribute %r' % (aa,))
                raise RpcError(400, 'MEDIA_INVALID')
        if key in srv.readonly:
            raise RpcError(403, srv.readonly[key])
        if rid in srv.random_seen:
            raise RpcError(500, 'RANDOM_ID_DUPLICATE')
        rh = self.reply_header(key, q)
        srv.random_seen[rid] = None
        data = b''.join(up['parts'][i] for i in range(f['parts']))
        if photo:
            w, h = jpeg_size(data)
            if w is None:
                raise RpcError(400, 'IMAGE_PROCESS_FAILED')
            if w + h > 10000 or max(w, h) > 20 * min(w, h):
                raise RpcError(400, 'PHOTO_INVALID_DIMENSIONS')
            if jpeg_has_metadata(data):
                srv.violation('sendMedia: the JPEG on the wire carries metadata (APPn / COM / trailing bytes)')
            ph = srv.add_photo(dc=2, sizes=(('m', max(1, w * 90 // max(w, h)), max(1, h * 90 // max(w, h)), 3000),
                                            ('y', w, h, 1000)))
            ph['sizes'][-1]['data'] = data
            m = srv.add_photo_message(key, q['message'], ph, out=True, push=False, date=int(time.time()), extra={'reply_to': rh} if rh else None)
            srv.sent_photos.append({'data': data, 'caption': q['message'], 'w': w, 'h': h, 'photo': ph, 'rid': rid})
        elif as_file:
            size = [(a['w'], a['h']) for a in media['attributes'] if a['_'] == 'documentAttributeImageSize']
            doc = srv.add_file(dc=2, data=data, mime=media['mime_type'], name=names[0], size=size[0] if size else None)
            m = srv.add_file_message(key, doc, q['message'], out=True, push=False, date=int(time.time()), extra={'reply_to': rh} if rh else None)
            th = srv.uploads.get((media.get('thumb') or {}).get('id'))
            srv.sent_files.append({'data': data, 'name': names[0], 'mime': media['mime_type'], 'caption': q['message'], 'key': key,
                                   'size': size[0] if size else None, 'thumb': th['parts'][0] if th else None, 'rid': rid})
        elif video:
            a = va[0]
            doc = srv.add_video(dc=2, data=data, duration=a['duration'], w=a['w'], h=a['h'], round_=bool(a.get('round_message')))
            m = srv.add_video_message(key, doc, q['message'], out=True, push=False, date=int(time.time()), extra={'reply_to': rh} if rh else None)
            srv.sent_videos.append({'data': data, 'attr': a, 'caption': q['message'], 'nosound': bool(media.get('nosound_video'))})
        else:
            doc = srv.add_voice(dc=2, data=data, duration=aa[0]['duration'], wave=aa[0]['waveform'])
            m = srv.add_voice_message(key, doc, out=True, push=False, date=int(time.time()), extra={'reply_to': rh} if rh else None)
        ents = self.check_entities('sendMedia', q, q['message'])
        if ents:
            m['entities'] = ents
        if media.get('ttl_seconds') is not None:                # echoed with the whole content: the client must drop it
            m['media']['ttl_seconds'] = media['ttl_seconds']
        srv.random_seen[rid] = (key, m['id'])
        srv.media_calls.append((key, rid, f['id'], f['parts']))
        upd = srv.update_for_message(key, m)
        style = srv.sent_style if srv.sent_style else 'updates'
        return srv.wrap_updates([{'_': 'updateMessageID', 'id': m['id'], 'random_id': rid}, upd], [key])

    def _media_checks(self, media):
        """The uploaded file of an inputMediaUploaded*: its assembled bytes, after the same checks sendMedia makes."""
        srv = self.srv
        f = media['file']
        up = srv.uploads.get(f['id'])
        if up is None or any(i not in up['parts'] for i in range(f['parts'])) or len(up['parts']) != f['parts']:
            raise RpcError(400, 'FILE_PARTS_INVALID')
        return b''.join(up['parts'][i] for i in range(f['parts']))

    def m_messages_uploadMedia(self, q):
        self.need_auth()
        srv = self.srv
        if self.resolve(q['peer']) is None:
            raise RpcError(400, 'PEER_ID_INVALID')
        if srv.upload_media_errors:
            err = srv.upload_media_errors.pop(0)
            if err:
                raise RpcError(400, err)
        media = q['media']
        data = self._media_checks(media)
        if media['_'] == 'inputMediaUploadedPhoto':
            w, h = jpeg_size(data)
            if w is None or jpeg_has_metadata(data):
                srv.violation('uploadMedia: bad JPEG')
            ph = srv.add_photo(dc=2, sizes=(('y', w, h, 1000),))
            ph['sizes'][-1]['data'] = data
            srv.album_media[ph['id']] = ('photo', ph, data)
            return {'_': 'messageMediaPhoto', 'photo': srv.photo_tl(ph)}
        if media['_'] != 'inputMediaUploadedDocument' or media['mime_type'] != 'video/mp4':
            srv.violation('uploadMedia: media %s' % media['_'])
        a = [x for x in media['attributes'] if x['_'] == 'documentAttributeVideo'][0]
        doc = srv.add_video(dc=2, data=data, duration=a['duration'], w=a['w'], h=a['h'])
        srv.album_media[doc['id']] = ('video', doc, data)
        return {'_': 'messageMediaDocument', 'document': srv.video_tl(doc)}

    def m_messages_sendMultiMedia(self, q):
        self.need_auth()
        srv = self.srv
        key = self.resolve(q['peer'])
        if key is None:
            raise RpcError(400, 'PEER_ID_INVALID')
        items = q['multi_media']
        if not 2 <= len(items) <= 10:
            srv.violation('sendMultiMedia: %d items' % len(items))
        if srv.multi_errors:
            raise RpcError(400, srv.multi_errors.pop(0))
        if any(i['random_id'] in srv.random_seen for i in items):
            raise RpcError(500, 'RANDOM_ID_DUPLICATE')
        rh = self.reply_header(key, q)
        gid = srv.rnd.randrange(1, 2 ** 62)
        upd, sent = [], []
        for it in items:
            m = it['media']
            if m['_'] not in ('inputMediaPhoto', 'inputMediaDocument') or m['id']['id'] not in srv.album_media:
                raise RpcError(400, 'MEDIA_INVALID')
            kind, obj, data = srv.album_media[m['id']['id']]
            if m['id']['file_reference'] != obj['ref']:
                raise RpcError(400, 'FILE_REFERENCE_EXPIRED')
            extra = {'grouped_id': gid}
            if rh:
                extra['reply_to'] = rh
            if kind == 'photo':
                msg = srv.add_photo_message(key, it['message'], obj, out=True, push=False, date=int(time.time()), extra=extra)
            else:
                msg = srv.add_video_message(key, obj, it['message'], out=True, push=False, date=int(time.time()), extra=extra)
            srv.random_seen[it['random_id']] = (key, msg['id'])
            upd += [{'_': 'updateMessageID', 'id': msg['id'], 'random_id': it['random_id']}, srv.update_for_message(key, msg)]
            sent.append((kind, data, it['message']))
        srv.albums_sent.append(sent)
        srv.album_entities.append([it.get('entities') for it in items])
        return srv.wrap_updates(upd, [key])

    def _send_sticker(self, q, key, media, rid):
        srv = self.srv
        idoc = media['id']
        doc = srv.docs.get(idoc.get('id')) if idoc['_'] == 'inputDocument' else None
        if doc is None or not doc.get('sticker') or doc['access_hash'] != idoc['access_hash']:
            raise RpcError(400, 'MEDIA_INVALID')
        extra = [k for k in media if k not in ('_', 'id', 'flags') and media[k] not in (None, False)]
        if extra or q['message'] != '':
            srv.violation('sendMedia: sticker with extra fields %s / text %r' % (extra, q['message']))
        srv.sticker_sends.append((key, rid, doc['id']))
        if idoc['file_reference'] != doc['ref']:
            raise RpcError(400, 'FILE_REFERENCE_EXPIRED')
        if doc.get('always_expired'):
            raise RpcError(400, 'FILE_REFERENCE_EXPIRED')
        if key in srv.readonly:
            raise RpcError(403, srv.readonly[key])
        if rid in srv.random_seen:
            raise RpcError(500, 'RANDOM_ID_DUPLICATE')
        rh = self.reply_header(key, q)
        m = srv.add_sticker_message(key, doc, out=True, push=False, date=int(time.time()), extra={'reply_to': rh} if rh else None)
        srv.random_seen[rid] = (key, m['id'])
        srv.stk_recent = [doc] + [d for d in srv.stk_recent if d is not doc]
        return srv.wrap_updates([{'_': 'updateMessageID', 'id': m['id'], 'random_id': rid}, srv.update_for_message(key, m)], [key])

    # ------------------------------------------------------------------ sticker library
    def m_messages_getAllStickers(self, q):
        self.need_auth()
        srv = self.srv
        srv.stk_calls.append(('all', q['hash']))
        inst = [s for s in srv.stk_sets if s['installed']]
        h = srv.stk_hash([(s['id'], s['hash']) for s in inst])
        if q['hash'] == h:
            return {'_': 'messages.allStickersNotModified'}
        return {'_': 'messages.allStickers', 'hash': h, 'sets': [srv.set_tl(s) for s in inst]}

    def m_messages_getStickerSet(self, q):
        self.need_auth()
        srv = self.srv
        ss = q['stickerset']
        if ss['_'] == 'inputStickerSetID':
            found = [s for s in srv.stk_sets if s['id'] == ss['id'] and s['access_hash'] == ss['access_hash']]
        else:
            name = ss['short_name'].decode() if isinstance(ss['short_name'], bytes) else ss['short_name']
            found = [s for s in srv.stk_sets if s['short'] == name]
        if not found:
            raise RpcError(400, 'STICKERSET_INVALID')
        s = found[0]
        srv.stk_calls.append(('set', s['id'], q['hash']))
        if q['hash'] == s['hash']:
            return {'_': 'messages.stickerSetNotModified'}
        return {'_': 'messages.stickerSet', 'set': srv.set_tl(s), 'packs': [], 'keywords': [],
                'documents': [srv.sticker_tl(d) for d in s['docs']]}

    def _stk_list(self, q, docs, name, extra):
        self.need_auth()
        srv = self.srv
        srv.stk_calls.append((name, q['hash']))
        h = srv.stk_hash([(d['id'], 0) for d in docs])
        if q['hash'] == h:
            return {'_': 'messages.%sStickersNotModified' % name}
        r = {'_': 'messages.%sStickers' % name, 'hash': h, 'packs': [], 'stickers': [srv.sticker_tl(d) for d in docs]}
        r.update(extra)
        return r

    def m_messages_getRecentStickers(self, q):
        return self._stk_list(q, self.srv.stk_recent, 'recent', {'dates': [1600000000] * len(self.srv.stk_recent)})

    def m_messages_getFavedStickers(self, q):
        return self._stk_list(q, self.srv.stk_faved, 'faved', {})

    def m_messages_installStickerSet(self, q):
        self.need_auth()
        srv = self.srv
        ss = q['stickerset']
        found = [s for s in srv.stk_sets if ss['_'] == 'inputStickerSetID' and s['id'] == ss['id'] and s['access_hash'] == ss['access_hash']]
        if not found or q['archived']:
            raise RpcError(400, 'STICKERSET_INVALID')
        found[0]['installed'] = True
        srv.stk_calls.append(('install', found[0]['id']))
        return {'_': 'messages.stickerSetInstallResultSuccess'}

    def _mark_listened(self, key_ok, ids):
        for key, lst in self.srv.msgs.items():
            if key_ok(key):
                for m in lst:
                    if m['id'] in ids:
                        m.pop('media_unread', None)

    def m_messages_readMessageContents(self, q):
        self.need_auth()
        srv = self.srv
        srv.contents_calls.append(('messages', list(q['id'])))
        self._mark_listened(lambda k: k[0] != 'channel', set(q['id']))
        srv.pts += 1
        return {'_': 'messages.affectedMessages', 'pts': srv.pts, 'pts_count': 1}

    def m_channels_readMessageContents(self, q):
        self.need_auth()
        srv = self.srv
        key = self.resolve_channel(q['channel'])
        srv.contents_calls.append(('channel', list(q['id'])))
        self._mark_listened(lambda k: k == key, set(q['id']))
        return True

    # ------------------------------------------------------------------ contacts
    def resolve_user(self, iu):
        srv = self.srv
        if iu['_'] == 'inputUserSelf':
            return self.key.user_id
        if iu['_'] != 'inputUser':
            srv.violation('unexpected InputUser %s' % iu['_'])
            raise RpcError(400, 'USER_ID_INVALID')
        rec = srv.users.get(iu['user_id'])
        if rec is None or rec.get('access_hash') != iu['access_hash']:
            srv.violation('inputUser with a wrong access_hash for %s' % iu['user_id'])
            raise RpcError(400, 'USER_ID_INVALID')
        return iu['user_id']

    def m_users_getUsers(self, q):
        # the own account as the store sees it (with the profile picture), instead of the plain login dictionary
        srv = self.srv
        ids = q['id']
        if len(ids) != 1 or ids[0]['_'] != 'inputUserSelf':
            srv.violation('users.getUsers: expected [inputUserSelf]')
        self.need_auth()
        return [srv.user_tl(self.key.user_id)] if self.key.user_id in srv.users else super().m_users_getUsers(q)

    def m_contacts_getContacts(self, q):
        self.need_auth()
        srv = self.srv
        srv.contact_calls.append(('getContacts', q['hash']))
        if q['hash'] != 0 and srv.contacts_hash_ok:
            return {'_': 'contacts.contactsNotModified'}
        uids = sorted(srv.contacts)
        return {'_': 'contacts.contacts', 'contacts': [{'_': 'contact', 'user_id': u, 'mutual': srv.contacts[u]} for u in uids],
                'saved_count': 0, 'users': [srv.user_tl(u) for u in uids if u in srv.users]}

    def m_contacts_importContacts(self, q):
        self.need_auth()
        srv = self.srv
        imported, users, retry = [], [], []
        srv.book_batches.append(len(q['contacts']))
        for ic in q['contacts']:
            if ic['_'] != 'inputPhoneContact':
                srv.violation('importContacts: %s' % ic['_'])
                continue
            ph = ic['phone']
            if not re.fullmatch(r'\+?[0-9]+', ph):
                srv.violation('importContacts: bad phone: %r' % ph)
            if not (ic['first_name'] or ic['last_name']):
                raise RpcError(400, 'CONTACT_NAME_EMPTY')
            if ph in srv.retry_phones:                 # "try again later": nothing is saved for it this time
                srv.retry_phones[ph] -= 1
                if srv.retry_phones[ph] <= 0:
                    del srv.retry_phones[ph]
                retry.append(ic['client_id'])
                srv.contact_calls.append(('importRetry', ph))
                continue
            srv.contact_calls.append(('importContacts', ph, ic['first_name'], ic['last_name']))
            srv.saved_phones.add(ph)
            for uid, u in srv.users.items():
                if u.get('phone') == ph.lstrip('+') and uid != srv.me:
                    srv.contacts[uid] = u.get('mutual', False)
                    u['first'], u['last'] = ic['first_name'], ic['last_name'] or None
                    imported.append({'_': 'importedContact', 'user_id': uid, 'client_id': ic['client_id']})
                    users.append(srv.user_tl(uid))
                    srv.saved_phones.discard(ph)
        return {'_': 'contacts.importedContacts', 'imported': imported, 'popular_invites': [], 'retry_contacts': retry,
                'users': users}

    def m_contacts_deleteByPhones(self, q):
        self.need_auth()
        srv = self.srv
        srv.delete_batches.append(len(q['phones']))
        for ph in q['phones']:
            if not re.fullmatch(r'\+?[0-9]+', ph):
                srv.violation('deleteByPhones: bad phone: %r' % ph)
            srv.contact_calls.append(('deleteByPhones', ph))
            for uid, u in srv.users.items():
                if u.get('phone') == ph.lstrip('+') and uid != srv.me:
                    srv.contacts.pop(uid, None)
        return True

    def m_contacts_resetSaved(self, q):
        self.need_auth()
        srv = self.srv
        srv.contact_calls.append(('resetSaved',))
        srv.saved_phones.clear()
        return True

    def m_contacts_addContact(self, q):
        self.need_auth()
        srv = self.srv
        if q.get('add_phone_privacy_exception'):
            srv.violation('addContact: add_phone_privacy_exception must not be set')
        uid = self.resolve_user(q['id'])
        if uid == srv.me or uid not in srv.users:
            raise RpcError(400, 'CONTACT_ID_INVALID')
        if not (q['first_name'] or q['last_name']):
            raise RpcError(400, 'CONTACT_NAME_EMPTY')
        srv.contact_calls.append(('addContact', uid, q['first_name'], q['last_name'], q['phone']))
        srv.contacts[uid] = srv.users[uid].get('mutual', False)
        srv.users[uid]['first'], srv.users[uid]['last'] = q['first_name'], q['last_name'] or None
        return srv.wrap_updates([], [('user', uid)])

    def m_contacts_deleteContacts(self, q):
        self.need_auth()
        srv = self.srv
        keys = []
        for iu in q['id']:
            uid = self.resolve_user(iu)
            srv.contact_calls.append(('deleteContacts', uid))
            srv.contacts.pop(uid, None)
            keys.append(('user', uid))
        return srv.wrap_updates([], keys)

    def m_contacts_resolveUsername(self, q):
        self.need_auth()
        srv = self.srv
        name = q['username']
        srv.contact_calls.append(('resolveUsername', name))
        if not re.match(r'^[A-Za-z][A-Za-z0-9_]{3,31}$', name):
            raise RpcError(400, 'USERNAME_INVALID')
        for uid, u in srv.users.items():
            if (u.get('username') or '').lower() == name.lower():
                users, chats = srv.entities([('user', uid)])
                return {'_': 'contacts.resolvedPeer', 'peer': srv.peer_tl(('user', uid)), 'chats': chats, 'users': users}
        for cid, c in srv.channels.items():
            if (c.get('username') or '').lower() == name.lower():
                users, chats = srv.entities([('channel', cid)])
                return {'_': 'contacts.resolvedPeer', 'peer': srv.peer_tl(('channel', cid)), 'chats': chats, 'users': users}
        raise RpcError(400, 'USERNAME_NOT_OCCUPIED')


class ChatsServer(ls.LoginServer):
    def __init__(self, rsa, api_id, api_hash, default_home=2):
        self.typing_log = []
        self.text_searches, self.text_search_error = [], None
        self.pin_log, self.mark_log, self.pinmsg_log, self.pin_searches = [], [], [], []
        self.pin_cap, self.pin_error = 5, None
        self.drafts, self.draft_log, self.draft_error = {}, [], None
        ls.LoginServer.__init__(self, rsa, api_id, api_hash, default_home)
        self.live = []
        self.defaults = {}              # 'users' | 'chats' | 'broadcasts' -> default mute_until
        self.notify_calls = []          # classes asked with account.getNotifySettings
        self.users, self.chats, self.channels = {}, {}, {}
        self.msgs = {}                  # key -> list of Message dicts (sorted by id)
        self.getdialogs_folders = []    # folder_id of every messages.getDialogs call
        self.folder_calls = []          # (key, folder_id) of every folders.editPeerFolders entry
        self.folder_error = None
        self.dialogs = {}               # key -> dict(read_in, read_out, pinned, pin_order, mute_until, folder, unread_mark)
        self.readonly = {}              # key -> error text for sendMessage
        self.pts = 100                  # common box
        self.chpts = {}                 # channel id -> pts
        self.seq = 0
        self.next_id = 1000             # common message id counter
        self.chnext = {}                # channel id -> next message id
        self.random_seen = {}
        self.sent_random_ids = []
        self.read_calls = []
        self.t = int(time.time()) - 200000
        self.legacy_peer = False        # incoming private messages: peer_id = me, from_id = other
        self.sent_style = None          # 'short' | 'updates' | None (by chat type)
        self.echo = None                # None | 'before' | 'after': also push the new message as an update
        self.before = {}                # method -> [callable returning Updates]: run before the method, pushed before its result
        self.pre = {}                   # method -> [callable returning Updates]: run after the method, pushed before its result
        self.history_slice = True       # messages.messagesSlice (else messages.messages when everything fits)
        self.me = None
        self.pin_counter = 0
        self.saved_no_out = True
        self.contacts = {}              # uid -> mutual (bool)
        self.contact_calls = []         # (method, summary)
        self.book_batches = []          # sizes of the importContacts requests
        self.delete_batches = []        # sizes of the deleteByPhones requests
        self.saved_phones = set()       # numbers saved on the account that are not Telegram users (contacts.getSaved)
        self.retry_phones = {}          # phone -> number of times importContacts answers retry_contacts for it
        self.contacts_hash_ok = False
        self.photos = {}                # photo id -> dict(id, access_hash, ref, dc, sizes=[dict(type, w, h, data)], stripped)
        self.avatars = {}               # photo id -> dict(key, dc, small, big)
        self.exports = {}               # auth.exportAuthorization id -> (bytes, user id, dc)
        self.cdn = set()                # photo ids answered with upload.fileCdnRedirect
        self.getfile_log = []           # (dc, photo id, offset, limit) of every served chunk
        self.getfile_mutate = None      # fn(dc, pid, offset, limit, chunk) -> chunk: short/oversized/garbage answers
        self.cfg_over = {}              # overrides of help.getConfig (edit_time_limit, revoke_*, ...)
        self.edit_calls, self.delete_calls, self.fwd_calls = [], [], []
        self.edit_error = self.delete_error = self.fwd_error = self.profile_error = self.mute_error = None
        self.deleted_for = {'me': [], 'revoke': []}
        self.blocked = set()            # user ids that blocked us: forwarding to them fails
        self.hidden_origin = {}         # (key, id) -> name shown as the origin of a forward ("hidden account")
        self.profile_calls, self.photo_calls, self.mute_calls = [], [], []
        self.seen_calls, self.readers, self.app_config, self.seen_error = [], {}, {}, None    # readers: (key, msg id) -> [(uid, date)]
        self.user_photos = {}           # uid -> [photo dicts of add_photo], newest first
        self.photos_plain = False       # answer photos.photos (no count) even for a partial page
        self.mute_until = {}            # key -> mute_until set with account.updateNotifySettings
        self.docs = {}                  # voice document id -> dict(id, access_hash, ref, dc, data, duration, wave, msgs)
        self.uploads = {}               # file id -> dict(parts={n: bytes}, big, total, dc)
        self.upload_log = []            # (dc, method, file_id, part) of every saveFilePart / saveBigFilePart served
        self.reply_log = []             # (key, replied message id) of every send that carried inputReplyToMessage
        self.getmsg_calls = []          # ids asked by messages.getMessages / channels.getMessages
        self.search_calls, self.counter_calls = [], []      # shared media
        self.search_error, self.search_page = None, 100
        self.sent_videos = []
        self.album_entities = []
        self.album_media, self.albums_sent = {}, []     # uploadMedia results by id; every sendMultiMedia: (kind, bytes, caption)
        self.upload_media_errors, self.multi_errors = [], []
        self.sent_files = []             # every document sent as a file: bytes, name, mime, caption
        self.sent_photos = []           # every photo created by sendMedia: bytes, caption, size, the photo record
        self.media_calls = []           # (key, random_id, file_id, parts) of every sendMedia that created a message
        self.contents_calls = []        # (kind, [ids]) of every readMessageContents
        self.media_ttls = []
        self.media_errors = []          # errors for the next sendMedia calls (after the random id was logged)
        self.stk_sets = []              # sticker sets: dict(id, access_hash, short, title, hash, docs, installed, thumb, masks, emojis)
        self.stk_recent, self.stk_faved = [], []
        self.stk_calls = []             # every sticker library request
        self.sticker_sends = []         # (key, random_id, doc id) of every sendMedia of a sticker

    def stk_hash(self, pairs):
        h = 0
        for a, b in pairs:
            h = (h * 1000003 + a + b) & 0x7fffffffffff
        return h or 1

    def add_sticker_set(self, sid, short, title, n=3, installed=True, thumb=None, data=None, **kw):
        s = {'id': sid, 'access_hash': sid * 7 + 1, 'short': short, 'title': title, 'hash': sid % 1000 + 5, 'installed': installed,
             'thumb': thumb, 'docs': []}
        s.update(kw)
        for i in range(n):
            d = self.add_sticker(set_name=None, set_id=sid, data=data, thumbs={'m': data} if data else None)
            d['set_hash'] = s['access_hash']
            s['docs'].append(d)
        self.stk_sets.append(s)
        return s

    def set_tl(self, s):
        o = {'_': 'stickerSet', 'id': s['id'], 'access_hash': s['access_hash'], 'title': s['title'], 'short_name': s['short'],
             'count': len(s['docs']), 'hash': s['hash']}
        if s['installed']:
            o['installed_date'] = 1600000000
        for f in ('masks', 'emojis'):
            if s.get(f):
                o[f] = True
        if s['thumb'] is not None:
            o['thumbs'] = [{'_': 'photoSize', 'type': 's', 'w': 100, 'h': 100, 'size': len(s['thumb'])}]
            o['thumb_dc_id'] = 2
            o['thumb_version'] = 3
        return o

    def config(self, dc):
        c = ls.LoginServer.config(self, dc)
        c.update(self.cfg_over)
        return c

    def start(self):
        base = ls.LoginServer.start(self)
        return base

    def _accept(self, ls_, dc):
        while not self._stop:
            try:
                s, _ = ls_.accept()
            except OSError:
                return
            s.settimeout(45)
            with self.lock:
                self.conns.append(s)
                self.connections[dc] += 1
            import threading
            threading.Thread(target=ChatConn(self, s, dc).run, daemon=True).start()

    # ------------------------------------------------------------------ account
    def account(self, phone='393331234567'):
        a = self.add_account(phone, home=2)
        self.me = a.uid
        self.users[a.uid] = {'id': a.uid, 'access_hash': self.rnd.randrange(1, 2 ** 62), 'first': a.first,
                             'last': a.last, 'username': a.username, 'self': True}
        return a

    # ------------------------------------------------------------------ photos
    @staticmethod
    def make_jpeg(size, seed):
        body = bytes((seed * 31 + i * 7 + (i >> 8)) & 0xff for i in range(size - 4))
        return b'\xff\xd8' + body + b'\xff\xd9'

    def add_photo(self, dc=2, sizes=None, stripped=True, announced_dc=None):
        pid = self.rnd.randrange(1, 2 ** 62)
        sizes = sizes or (('m', 90, 60, 3000), ('x', 320, 213, 150000), ('y', 1280, 853, 300000))
        ph = {'id': pid, 'access_hash': self.rnd.randrange(1, 2 ** 62), 'ref': os.urandom(24), 'dc': dc,
              'announced_dc': announced_dc,
              'sizes': [{'type': t[0], 'w': t[1], 'h': t[2], 'data': self.make_jpeg(t[3], pid & 0xff),
                         'announce': t[4] if len(t) > 4 else None} for t in sizes],
              'stripped': bytes([1, 16, 24]) + os.urandom(30) if stripped else None, 'msgs': []}
        self.photos[pid] = ph
        return ph

    def photo_tl(self, ph):
        sz = []
        if ph['stripped']:
            sz.append({'_': 'photoStrippedSize', 'type': 'i', 'bytes': ph['stripped']})
        for x in ph['sizes']:
            sz.append({'_': 'photoSize', 'type': x['type'], 'w': x['w'], 'h': x['h'],
                       'size': x['announce'] if x['announce'] is not None else len(x['data'])})
        return {'_': 'photo', 'id': ph['id'], 'access_hash': ph['access_hash'], 'file_reference': ph['ref'],
                'date': 1600000000, 'sizes': sz, 'dc_id': ph['announced_dc'] or ph['dc']}

    def add_photo_message(self, key, text, ph, **kw):
        m = self.add_message(key, text, media={'_': 'messageMediaPhoto', 'photo': self.photo_tl(ph)}, **kw)
        ph['msgs'].append(m)
        return m

    def add_voice(self, dc=2, data=None, duration=7, wave=None, announced_size=None):
        did = self.rnd.randrange(1, 2 ** 62)
        doc = {'id': did, 'access_hash': self.rnd.randrange(1, 2 ** 62), 'ref': os.urandom(24), 'dc': dc,
               'data': data if data is not None else b'OggS' + os.urandom(3000), 'duration': duration,
               'wave': wave if wave is not None else bytes((i * 5) & 0xff for i in range(63)),
               'announced_size': announced_size, 'msgs': []}
        self.docs[did] = doc
        return doc

    def doc_tl(self, doc):
        return {'_': 'document', 'id': doc['id'], 'access_hash': doc['access_hash'], 'file_reference': doc['ref'],
                'date': 1600000000, 'mime_type': 'audio/ogg',
                'size': doc['announced_size'] if doc['announced_size'] is not None else len(doc['data']),
                'dc_id': doc['dc'],
                'attributes': [{'_': 'documentAttributeAudio', 'voice': True, 'duration': doc['duration'],
                                'waveform': doc['wave']}]}

    def add_video(self, dc=2, data=None, duration=5.0, w=640, h=480, round_=False, thumbs=None, announced_size=None, mime='video/mp4'):
        """A video (or round video message) document. thumbs: {type: JPEG bytes}, served by getFile with that thumb_size."""
        did = self.rnd.randrange(1, 2 ** 62)
        doc = {'id': did, 'access_hash': self.rnd.randrange(1, 2 ** 62), 'ref': os.urandom(24), 'dc': dc,
               'data': data if data is not None else b'\x00\x00\x00\x18ftypisom' + os.urandom(4000), 'video': True,
               'duration': duration, 'w': w, 'h': h, 'round': round_, 'thumbs': thumbs or {}, 'mime': mime,
               'announced_size': announced_size, 'msgs': []}
        self.docs[did] = doc
        return doc

    def video_tl(self, doc):
        th = [{'_': 'photoStrippedSize', 'type': 'i', 'bytes': b'\x01\x28\x28' + b'\x00' * 40}]
        for ty, jpg in doc['thumbs'].items():
            th.append({'_': 'photoSize', 'type': ty, 'w': 320, 'h': 240, 'size': len(jpg)})
        return {'_': 'document', 'id': doc['id'], 'access_hash': doc['access_hash'], 'file_reference': doc['ref'],
                'date': 1600000000, 'mime_type': doc['mime'], 'thumbs': th,
                'size': doc['announced_size'] if doc['announced_size'] is not None else len(doc['data']),
                'dc_id': doc['dc'],
                'attributes': [dict({'_': 'documentAttributeVideo', 'round_message': doc['round'], 'supports_streaming': True,
                                     'duration': doc['duration'], 'w': doc['w'], 'h': doc['h']},
                                    **({'video_codec': doc['codec']} if doc.get('codec') else {}))]}

    def add_video_message(self, key, doc, text='', ttl=None, **kw):
        media = {'_': 'messageMediaDocument', 'round': doc['round'], 'video': True, 'document': self.video_tl(doc)}
        if ttl:
            media['ttl_seconds'] = ttl
        if doc.get('alts'):
            media['alt_documents'] = [self.video_tl(a) for a in doc['alts']]
        m = self.add_message(key, text, media=media, **kw)
        doc['msgs'].append(m)
        for a in doc.get('alts', []):
            a['msgs'].append(m)
        return m

    def add_gif(self, dc=2, data=None, w=320, h=240, duration=2.0, thumbs=None, announced_size=None, mime='video/mp4'):
        """An animated MP4 document (documentAttributeAnimated), the usual "GIF"."""
        doc = self.add_video(dc=dc, data=data, duration=duration, w=w, h=h, thumbs=thumbs, announced_size=announced_size, mime=mime)
        doc['gif'] = True
        return doc

    def add_gif_message(self, key, doc, text='', **kw):
        d = self.video_tl(doc)
        d['attributes'].append({'_': 'documentAttributeAnimated'})
        m = self.add_message(key, text, media={'_': 'messageMediaDocument', 'document': d}, **kw)
        doc['msgs'].append(m)
        return m

    def add_file(self, dc=2, data=b'', mime='image/jpeg', name='IMG_0001.JPG', size=None, thumbs=None, announced_size=None):
        """A document sent as a file. size: (w, h) announced by documentAttributeImageSize, None = not announced."""
        did = self.rnd.randrange(1, 2 ** 62)
        doc = {'id': did, 'access_hash': self.rnd.randrange(1, 2 ** 62), 'ref': os.urandom(24), 'dc': dc, 'data': data, 'file': True,
               'video': True, 'mime': mime, 'name': name, 'wh': size, 'thumbs': thumbs or {}, 'announced_size': announced_size,
               'msgs': []}
        self.docs[did] = doc
        return doc

    def file_tl(self, doc):
        th = [{'_': 'photoStrippedSize', 'type': 'i', 'bytes': b'\x01\x28\x28' + b'\x00' * 40}]
        for ty, jpg in doc['thumbs'].items():
            th.append({'_': 'photoSize', 'type': ty, 'w': 320, 'h': 240, 'size': len(jpg)})
        at = [{'_': 'documentAttributeFilename', 'file_name': doc['name']}]
        if doc['wh']:
            at.insert(0, {'_': 'documentAttributeImageSize', 'w': doc['wh'][0], 'h': doc['wh'][1]})
        return {'_': 'document', 'id': doc['id'], 'access_hash': doc['access_hash'], 'file_reference': doc['ref'],
                'date': 1600000000, 'mime_type': doc['mime'], 'thumbs': th,
                'size': doc['announced_size'] if doc['announced_size'] is not None else len(doc['data']),
                'dc_id': doc['dc'], 'attributes': at}

    def add_file_message(self, key, doc, text='', **kw):
        m = self.add_message(key, text, media={'_': 'messageMediaDocument', 'document': self.file_tl(doc)}, **kw)
        doc['msgs'].append(m)
        return m

    def add_sticker(self, dc=2, data=None, mime='image/webp', alt='\U0001F600', set_name='cats', thumbs=None, announced_size=None,
                    w=512, h=512, set_id=None, mask=False):
        """A sticker document. thumbs: {type: bytes (WebP or JPEG)}, served by getFile with that thumb_size.
        set_name None: the set is announced by id only (the usual case: no name is known)."""
        did = self.rnd.randrange(1, 2 ** 62)
        doc = {'id': did, 'access_hash': self.rnd.randrange(1, 2 ** 62), 'ref': os.urandom(24), 'dc': dc,
               'data': data if data is not None else b'RIFF\x00\x00\x00\x00WEBP' + os.urandom(100), 'sticker': True,
               'alt': alt, 'set_name': set_name, 'set_id': set_id, 'mask': mask, 'w': w, 'h': h, 'thumbs': thumbs or {}, 'mime': mime,
               'announced_size': announced_size, 'msgs': []}
        self.docs[did] = doc
        return doc

    def sticker_tl(self, doc):
        th = [{'_': 'photoStrippedSize', 'type': 'i', 'bytes': b'\x01\x28\x28' + b'\x00' * 40}]
        for ty, blob in doc['thumbs'].items():
            th.append({'_': 'photoSize', 'type': ty, 'w': 128, 'h': 128, 'size': len(blob)})
        ss = ({'_': 'inputStickerSetShortName', 'short_name': doc['set_name']} if doc['set_name'] else
              {'_': 'inputStickerSetID', 'id': doc['set_id'] or 77, 'access_hash': doc.get('set_hash', 78)})
        return {'_': 'document', 'id': doc['id'], 'access_hash': doc['access_hash'], 'file_reference': doc['ref'],
                'date': 1600000000, 'mime_type': doc['mime'], 'thumbs': th,
                'size': doc['announced_size'] if doc['announced_size'] is not None else len(doc['data']),
                'dc_id': doc['dc'],
                'attributes': [{'_': 'documentAttributeImageSize', 'w': doc['w'], 'h': doc['h']},
                               {'_': 'documentAttributeSticker', 'mask': doc['mask'], 'alt': doc['alt'], 'stickerset': ss}]}

    def add_sticker_message(self, key, doc, text='', **kw):
        media = {'_': 'messageMediaDocument', 'document': self.sticker_tl(doc)}
        m = self.add_message(key, text, media=media, **kw)
        doc['msgs'].append(m)
        return m

    def add_voice_message(self, key, doc, text='', ttl=None, **kw):
        media = {'_': 'messageMediaDocument', 'voice': True, 'document': self.doc_tl(doc)}
        if ttl:
            media['ttl_seconds'] = ttl
        extra = dict(kw.pop('extra', None) or {})
        extra.setdefault('media_unread', True)
        m = self.add_message(key, text, media=media, extra=extra, **kw)
        doc['msgs'].append(m)
        return m

    def rotate_doc_ref(self, doc, error=None):
        doc['ref'] = os.urandom(24)
        if error:
            doc['ref_error'] = error
        for m in doc['msgs']:
            for d in [m['media']['document']] + m['media'].get('alt_documents', []):
                if d['id'] == doc['id']:
                    d['file_reference'] = doc['ref']

    def listen_remote(self, key, ids, push=True):
        """The voice messages `ids` of `key` were listened to on another device."""
        for m in self.msgs.get(key, []):
            if m['id'] in ids:
                m.pop('media_unread', None)
        if push:
            if key[0] == 'channel':
                u = {'_': 'updateChannelReadMessagesContents', 'channel_id': key[1], 'messages': list(ids)}
            else:
                self.pts += 1
                u = {'_': 'updateReadMessagesContents', 'messages': list(ids), 'pts': self.pts, 'pts_count': 1}
            self.push_updates(self.wrap_updates([u], [key]))

    def rotate_ref(self, ph, error=None):
        """The server issues a new file reference: the old one now fails with FILE_REFERENCE_EXPIRED (or `error`)."""
        ph['ref'] = os.urandom(24)
        if error:
            ph['ref_error'] = error
        for m in ph['msgs']:
            m['media']['photo']['file_reference'] = ph['ref']

    def set_avatar(self, key, dc=2, small=2500, big=40000):
        pid = self.rnd.randrange(1, 2 ** 62)
        self.avatars[pid] = {'key': key, 'dc': dc, 'small': self.make_jpeg(small, pid & 0xff),
                             'big': self.make_jpeg(big, (pid >> 3) & 0xff)}
        tl = ({'_': 'userProfilePhoto', 'photo_id': pid, 'dc_id': dc} if key[0] == 'user'
              else {'_': 'chatPhoto', 'photo_id': pid, 'dc_id': dc})
        {'user': self.users, 'chat': self.chats, 'channel': self.channels}[key[0]][key[1]]['photo'] = tl
        return pid

    # ------------------------------------------------------------------ entities
    def add_user(self, uid, first, last=None, username=None, **kw):
        u = {'id': uid, 'access_hash': self.rnd.randrange(1, 2 ** 62), 'first': first, 'last': last,
             'username': username}
        u.update(kw)
        self.users[uid] = u
        return u

    def add_chat(self, cid, title, participants=3, **kw):
        c = {'id': cid, 'title': title, 'participants': participants}
        c.update(kw)
        self.chats[cid] = c
        return c

    def add_channel(self, cid, title, broadcast=False, megagroup=None, **kw):
        c = {'id': cid, 'access_hash': self.rnd.randrange(1, 2 ** 62), 'title': title, 'broadcast': broadcast,
             'megagroup': (not broadcast) if megagroup is None else megagroup}
        c.update(kw)
        self.channels[cid] = c
        self.chpts.setdefault(cid, 500)
        self.chnext.setdefault(cid, 10)
        return c

    def user_tl(self, uid, as_min=False):
        u = self.users[uid]
        o = {'_': 'user', 'id': uid}
        if u.get('self'):
            o['self'] = True
        if u.get('deleted'):
            o['deleted'] = True
        if u.get('bot'):
            o['bot'] = True
            o['bot_info_version'] = 1                   # shares its flag with `bot`
        if u.get('verified'):
            o['verified'] = True
        if as_min or u.get('min'):
            o['min'] = True
            if u.get('first') is not None:
                o['first_name'] = 'min:' + u['first']          # min constructors may carry different (stale) data
        else:
            if not u.get('deleted'):
                o['access_hash'] = u['access_hash']
                if u.get('first') is not None:
                    o['first_name'] = u['first']
                if u.get('last'):
                    o['last_name'] = u['last']
                if u.get('username'):
                    o['username'] = u['username']
                if u.get('usernames'):
                    o['usernames'] = [{'_': 'username', 'editable': False, 'active': a, 'username': n}
                                      for n, a in u['usernames']]
                if u.get('phone'):
                    o['phone'] = u['phone']
                if u.get('status'):
                    o['status'] = u['status']
                if uid in self.contacts:
                    o['contact'] = True
                    if self.contacts[uid]:
                        o['mutual_contact'] = True
            elif u.get('hash_when_deleted'):
                o['access_hash'] = u['access_hash']
        if u.get('photo'):
            o['photo'] = u['photo']
        return o

    @staticmethod
    def rights_tl(r, kind):
        if r is None:
            return None
        if kind == 'admin':
            o = {'_': 'chatAdminRights'}
            for k, v in r.items():
                o[k] = bool(v)
            return o
        o = {'_': 'chatBannedRights', 'until_date': r.get('until_date', 0)}
        for k, v in r.items():
            if k != 'until_date':
                o[k] = bool(v)
        return o

    def chat_tl(self, cid):
        c = self.chats[cid]
        if c.get('forbidden'):
            return {'_': 'chatForbidden', 'id': cid, 'title': c['title']}
        o = {'_': 'chat', 'id': cid, 'title': c['title'], 'photo': c.get('photo') or {'_': 'chatPhotoEmpty'},
             'participants_count': c['participants'], 'date': 1600000000, 'version': 1}
        for f in ('creator', 'left', 'deactivated'):
            if c.get(f):
                o[f] = True
        if c.get('noforwards'):
            o['noforwards'] = True
        if c.get('migrated_to'):
            o['migrated_to'] = {'_': 'inputChannel', 'channel_id': c['migrated_to'],
                                'access_hash': self.channels[c['migrated_to']]['access_hash']}
        if c.get('admin_rights'):
            o['admin_rights'] = self.rights_tl(c['admin_rights'], 'admin')
        if c.get('default_banned'):
            o['default_banned_rights'] = self.rights_tl(c['default_banned'], 'ban')
        return o

    def channel_tl(self, cid, as_min=False):
        c = self.channels[cid]
        if c.get('forbidden'):
            o = {'_': 'channelForbidden', 'id': cid, 'access_hash': c['access_hash'], 'title': c['title']}
            if c['broadcast']:
                o['broadcast'] = True
            else:
                o['megagroup'] = True
            return o
        o = {'_': 'channel', 'id': cid, 'title': c['title'], 'photo': c.get('photo') or {'_': 'chatPhotoEmpty'},
             'date': 1600000000}
        if c['broadcast']:
            o['broadcast'] = True
        if c['megagroup']:
            o['megagroup'] = True
        for f in ('creator', 'left', 'verified', 'noforwards'):
            if c.get(f):
                o[f] = True
        if as_min or c.get('min'):
            o['min'] = True
            o['title'] = 'min:' + c['title']
            return o
        o['access_hash'] = c['access_hash']
        if c.get('username'):
            o['username'] = c['username']
        if c.get('participants'):
            o['participants_count'] = c['participants']
        if c.get('admin_rights'):
            o['admin_rights'] = self.rights_tl(c['admin_rights'], 'admin')
        if c.get('banned'):
            o['banned_rights'] = self.rights_tl(c['banned'], 'ban')
        if c.get('default_banned'):
            o['default_banned_rights'] = self.rights_tl(c['default_banned'], 'ban')
        return o

    def peer_tl(self, key):
        return {'_': {'user': 'peerUser', 'chat': 'peerChat', 'channel': 'peerChannel'}[key[0]],
                {'user': 'user_id', 'chat': 'chat_id', 'channel': 'channel_id'}[key[0]]: key[1]}

    def entities(self, keys, extra_users=(), min_users=()):
        users, chats, seen = [], [], set()
        uids = list(extra_users)
        for k in keys:
            if k[0] == 'user':
                uids.append(k[1])
            elif k[0] == 'chat':
                if k not in seen:
                    seen.add(k)
                    chats.append(self.chat_tl(k[1]))
            else:
                if k not in seen:
                    seen.add(k)
                    chats.append(self.channel_tl(k[1]))
        for u in dict.fromkeys(uids):
            if u in self.users:
                users.append(self.user_tl(u, as_min=u in min_users))
        return users, chats

    # ------------------------------------------------------------------ messages
    def next_date(self):
        self.t += 10
        return self.t

    def add_message(self, key, text, out=False, from_id=None, date=None, push=True, service=None, media=None,
                    extra=None, mid=None, bump_pts=True):
        """Creates a message in the box of `key`. Returns the Message dict. push=True also sends the update."""
        box = ('channel', key[1]) if key[0] == 'channel' else None
        if key[0] == 'channel':
            if mid is None:
                mid = self.chnext[key[1]]
            self.chnext[key[1]] = max(self.chnext[key[1]], mid) + 1
        else:
            if mid is None:
                self.next_id += 1
                mid = self.next_id
            else:
                self.next_id = max(self.next_id, mid)
        m = {'_': 'messageService' if service else 'message', 'id': mid, 'peer_id': self.peer_tl(key),
             'date': date if date is not None else self.next_date()}
        if out:
            m['out'] = True
        if key[0] == 'user':
            if out:
                m['from_id'] = self.peer_tl(('user', self.me))
            elif self.legacy_peer:
                m['from_id'] = self.peer_tl(key)
                m['peer_id'] = self.peer_tl(('user', self.me))
            else:
                m['from_id'] = self.peer_tl(key)
        elif from_id is not None:
            m['from_id'] = self.peer_tl(from_id if isinstance(from_id, tuple) else ('user', from_id))
        elif out:
            m['from_id'] = self.peer_tl(('user', self.me))
        if service:
            m['action'] = service
        else:
            m['message'] = text
            if media:
                m['media'] = media
        if extra:
            m.update(extra)
        if key == ('user', self.me) and self.saved_no_out:
            m.pop('out', None)                       # the real server does not set `out` in Saved Messages
            m['from_id'] = self.peer_tl(('user', self.me))
        lst = self.msgs.setdefault(key, [])
        lst.append(m)
        lst.sort(key=lambda x: x['id'])
        d = self.dialogs.setdefault(key, {'read_in': 0, 'read_out': 0, 'pinned': False, 'pin_order': 0,
                                          'mute_until': 0, 'folder': 0, 'unread_mark': False})
        if bump_pts:
            if key[0] == 'channel':
                self.chpts[key[1]] += 1
            else:
                self.pts += 1
        m_pts = self.chpts[key[1]] if key[0] == 'channel' else self.pts
        self._last_pts = m_pts
        if push:
            self.push_new(key, m)
        return m

    def update_for_message(self, key, m, edit=False):
        pts = self.chpts[key[1]] if key[0] == 'channel' else self.pts
        if key[0] == 'channel':
            name = 'updateEditChannelMessage' if edit else 'updateNewChannelMessage'
        else:
            name = 'updateEditMessage' if edit else 'updateNewMessage'
        return {'_': name, 'message': m, 'pts': pts, 'pts_count': 1}

    def senders(self, key, m):
        ids = []
        if key[0] == 'user':
            ids.append(key[1])
        f = m.get('from_id')
        if f and f['_'] == 'peerUser':
            ids.append(f['user_id'])
        return ids

    def wrap_updates(self, upds, keys, min_users=()):
        users, chats = self.entities(keys, extra_users=[self.me] if self.me else [], min_users=min_users)
        self.seq += 1
        return {'_': 'updates', 'updates': upds, 'users': users, 'chats': chats, 'date': int(time.time()),
                'seq': self.seq}

    def push_updates(self, upd):
        payload = self.schema.enc(('obj', 'Updates'), upd)
        self.push_raw(payload)

    def push_raw(self, payload):
        with self.lock:
            for c in list(self.live):
                try:
                    c.push(payload)
                except OSError:
                    pass

    def push_new(self, key, m, style=None, min_users=()):
        upd = self.update_for_message(key, m)
        style = style or ('short' if key[0] in ('user', 'chat') and not self.legacy_peer else 'updates')
        if (style == 'short' and key[0] == 'user' and 'media' not in m and m['_'] == 'message' and
                not m.get('out')):
            self.push_updates({'_': 'updateShortMessage', 'id': m['id'], 'user_id': key[1], 'message': m['message'],
                               'pts': upd['pts'], 'pts_count': 1, 'date': m['date'],
                               **({'reply_to': m['reply_to']} if m.get('reply_to') else {}),
                               **({'entities': m['entities']} if m.get('entities') else {})})
        else:
            self.push_updates(self.wrap_updates([upd], [key], min_users=min_users))

    def new_message(self, key, text, **kw):
        """Incoming message from the other side: stored and pushed."""
        style = kw.pop('style', None)
        min_users = kw.pop('min_users', ())
        m = self.add_message(key, text, push=False, **kw)
        self.push_new(key, m, style=style, min_users=min_users)
        return m

    def edit_message(self, key, mid, text, push=True):
        for m in self.msgs[key]:
            if m['id'] == mid:
                m['message'] = text
                m['edit_date'] = self.next_date()
                if key[0] == 'channel':
                    self.chpts[key[1]] += 1
                else:
                    self.pts += 1
                if push:
                    self.push_updates(self.wrap_updates([self.update_for_message(key, m, edit=True)], [key]))
                return m
        raise KeyError(mid)

    def delete_messages(self, key, ids, push=True):
        self.msgs[key] = [m for m in self.msgs[key] if m['id'] not in ids]
        if key[0] == 'channel':
            self.chpts[key[1]] += 1
            u = {'_': 'updateDeleteChannelMessages', 'channel_id': key[1], 'messages': list(ids),
                 'pts': self.chpts[key[1]], 'pts_count': len(ids)}
            self.chpts[key[1]] += len(ids) - 1
            u['pts'] = self.chpts[key[1]]
        else:
            self.pts += len(ids)
            u = {'_': 'updateDeleteMessages', 'messages': list(ids), 'pts': self.pts, 'pts_count': len(ids)}
        if push:
            self.push_updates(self.wrap_updates([u], []))

    def mark_read_remote(self, key, max_id, push=True):
        """The account read the chat on another device."""
        d = self.dialogs[key]
        d['read_in'] = max(d['read_in'], max_id)
        if push:
            left = self.unread(key)
            if key[0] == 'channel':
                u = {'_': 'updateReadChannelInbox', 'channel_id': key[1], 'max_id': max_id, 'still_unread_count': left,
                     'pts': self.chpts[key[1]]}
            else:
                self.pts += 1
                u = {'_': 'updateReadHistoryInbox', 'peer': self.peer_tl(key), 'max_id': max_id,
                     'still_unread_count': left, 'pts': self.pts, 'pts_count': 1}
            self.push_updates(self.wrap_updates([u], [key]))

    def peer_read_outbox(self, key, max_id, push=True):
        """The other side read our messages."""
        d = self.dialogs[key]
        d['read_out'] = max(d['read_out'], max_id)
        if push:
            if key[0] == 'channel':
                u = {'_': 'updateReadChannelOutbox', 'channel_id': key[1], 'max_id': max_id}
            else:
                self.pts += 1
                u = {'_': 'updateReadHistoryOutbox', 'peer': self.peer_tl(key), 'max_id': max_id,
                     'pts': self.pts, 'pts_count': 1}
            self.push_updates(self.wrap_updates([u], [key]))

    def unread(self, key):
        d = self.dialogs[key]
        if key == ('user', self.me):
            return 0
        return len([m for m in self.msgs.get(key, []) if not m.get('out') and m['id'] > d['read_in']])

    def pin_message(self, key, mid, on=True, silent=True, push=True):
        """Pins or unpins a message; returns the Updates (pushed too when another device did it)."""
        for m in self.msgs.get(key, []):
            if m['id'] == mid:
                if on:
                    m['pinned'] = True
                else:
                    m.pop('pinned', None)
        if key[0] == 'channel':
            self.chpts[key[1]] += 1
            u = {'_': 'updatePinnedChannelMessages', 'channel_id': key[1], 'messages': [mid], 'pts': self.chpts[key[1]],
                 'pts_count': 1}
        else:
            self.pts += 1
            u = {'_': 'updatePinnedMessages', 'peer': self.peer_tl(key), 'messages': [mid], 'pts': self.pts, 'pts_count': 1}
        if on:
            u['pinned'] = True
        upd = self.wrap_updates([u], [key])
        if push:
            self.push_updates(upd)
        return upd

    def draft_tl(self, key):
        if key not in self.drafts:
            return {'_': 'draftMessageEmpty', 'date': int(time.time())}
        text, reply, date = self.drafts[key]
        o = {'_': 'draftMessage', 'message': text, 'date': date}
        if reply:
            o['reply_to'] = {'_': 'inputReplyToMessage', 'reply_to_msg_id': reply}
        return o

    def set_draft_remote(self, key, text, reply=0, push=True):
        """Another device of the account wrote (or cleared, text '') a draft."""
        if text or reply:
            self.drafts[key] = (text, reply, int(time.time()))
        else:
            self.drafts.pop(key, None)
        if push:
            u = {'_': 'updateDraftMessage', 'peer': self.peer_tl(key), 'draft': self.draft_tl(key)}
            self.push_updates(self.wrap_updates([u], [key]))

    def typing(self, key, uid, action='sendMessageTypingAction'):
        """Somebody is doing something in the chat `key` (updateShort, no pts)."""
        a = {'_': action}
        if action.startswith('sendMessageUpload'):
            a['progress'] = 0
        f = {'_': 'peerUser', 'user_id': uid}
        u = ({'_': 'updateUserTyping', 'user_id': key[1], 'action': a} if key[0] == 'user' else
             {'_': 'updateChatUserTyping', 'chat_id': key[1], 'from_id': f, 'action': a} if key[0] == 'chat' else
             {'_': 'updateChannelUserTyping', 'channel_id': key[1], 'from_id': f, 'action': a})
        self.push_updates({'_': 'updateShort', 'update': u, 'date': int(time.time())})

    def set_status(self, uid, status, push=True):
        self.users[uid]['status'] = status
        if push:
            self.push_updates({'_': 'updateShort', 'update': {'_': 'updateUserStatus', 'user_id': uid, 'status': status},
                               'date': int(time.time())})

    def rename_user(self, uid, first, last=None, username=None, push=True):
        u = self.users[uid]
        u['first'], u['last'], u['username'] = first, last, username
        if push:
            self.push_updates({'_': 'updateShort', 'update': {'_': 'updateUserName', 'user_id': uid, 'first_name': first,
                               'last_name': last or '',
                               'usernames': [{'_': 'username', 'editable': True, 'active': True, 'username': username}]
                               if username else []}, 'date': int(time.time())})

    def contacts_reset(self, push=True):
        self.contacts.clear()
        if push:
            self.push_updates({'_': 'updateShort', 'update': {'_': 'updateContactsReset'}, 'date': int(time.time())})

    def set_default_mute(self, cls, until, push=True):
        """Default notification settings of a class ('users', 'chats', 'broadcasts')."""
        self.defaults[cls] = until
        if push:
            o = {'_': 'peerNotifySettings'}
            if until:
                o['mute_until'] = until
            name = {'users': 'notifyUsers', 'chats': 'notifyChats', 'broadcasts': 'notifyBroadcasts'}[cls]
            self.push_updates({'_': 'updateShort', 'update': {'_': 'updateNotifySettings', 'peer': {'_': name},
                               'notify_settings': o}, 'date': int(time.time())})

    def pin(self, key, on=True):
        d = self.dialogs[key]
        d['pinned'] = on
        self.pin_counter += 1
        d['pin_order'] = self.pin_counter

    # ------------------------------------------------------------------ result objects
    def state_obj(self):
        return {'_': 'updates.state', 'pts': self.pts, 'qts': 0, 'date': int(time.time()), 'seq': self.seq,
                'unread_count': 0}

    def top_of(self, key):
        lst = self.msgs.get(key, [])
        return lst[-1] if lst else None

    def folder_update(self, moved):
        return {'_': 'updateFolderPeers', 'folder_peers': [{'_': 'folderPeer', 'peer': self.peer_tl(k), 'folder_id': f}
                                                          for k, f in moved], 'pts': self.pts, 'pts_count': 1}

    def set_folder(self, key, folder, push=True):
        """The chat was archived / unarchived on another device (or the server auto-unarchived it)."""
        self.dialogs[key]['folder'] = folder
        if folder:
            self.dialogs[key]['pinned'] = False
        if push:
            self.pts += 1
            self.push_updates(self.wrap_updates([self.folder_update([(key, folder)])], [key]))

    def dialog_order(self, exclude_pinned, offset_date, offset_id, offset_peer, folder=0):
        keys = [k for k, d in self.dialogs.items() if d['folder'] == folder]
        pinned = sorted([k for k in keys if self.dialogs[k]['pinned']], key=lambda k: self.dialogs[k]['pin_order'])
        rest = [k for k in keys if not self.dialogs[k]['pinned']]
        rest.sort(key=lambda k: ((self.top_of(k) or {'date': 0})['date'], (self.top_of(k) or {'id': 0})['id']),
                  reverse=True)
        if offset_date:
            def before(k):
                t = self.top_of(k)
                return t is not None and (t['date'], t['id']) < (offset_date, offset_id)
            rest = [k for k in rest if before(k)]
        if offset_date == 0 and not exclude_pinned:
            if folder == 1:      # the real server heads the archive's first page with the MAIN list's pinned chats (no folder_id)
                main_pinned = sorted([k for k, d in self.dialogs.items() if d['folder'] == 0 and d['pinned']],
                                     key=lambda k: self.dialogs[k]['pin_order'])
                return main_pinned + pinned + rest
            return pinned + rest
        return rest

    def dialog_tl(self, key):
        d = self.dialogs[key]
        top = self.top_of(key)
        o = {'_': 'dialog', 'peer': self.peer_tl(key), 'top_message': top['id'] if top else 0,
             'read_inbox_max_id': d['read_in'], 'read_outbox_max_id': d['read_out'], 'unread_count': self.unread(key),
             'unread_mentions_count': 0, 'unread_reactions_count': 0, 'unread_poll_votes_count': 0,
             'notify_settings': {'_': 'peerNotifySettings'}}
        if d['pinned']:
            o['pinned'] = True
        if key in self.drafts:
            o['draft'] = self.draft_tl(key)
        if d['unread_mark']:
            o['unread_mark'] = True
        if d['mute_until']:
            o['notify_settings']['mute_until'] = d['mute_until']
        if key[0] == 'channel':
            o['pts'] = self.chpts[key[1]]
        if d['folder']:
            o['folder_id'] = d['folder']
        return o

    def dialogs_obj(self, keys, total, folder_entry=False):
        dialogs = [self.dialog_tl(k) for k in keys]
        tops = [self.top_of(k) for k in keys if self.top_of(k)]
        ukeys = list(keys)
        min_users = set()
        senders = []
        for m in tops:
            f = m.get('from_id')
            if f and f['_'] == 'peerUser':
                senders.append(f['user_id'])
        users, chats = self.entities(ukeys, extra_users=senders + ([self.me] if self.me else []),
                                     min_users=[u for u in senders if self.users.get(u, {}).get('min_in_dialogs')])
        if folder_entry and any(d['folder'] == 1 for d in self.dialogs.values()):
            arch = [k for k, d in self.dialogs.items() if d['folder'] == 1]
            ak = max(arch, key=lambda k: ((self.top_of(k) or {'date': 0})['date'], (self.top_of(k) or {'id': 0})['id']))
            cnt = {True: [0, 0], False: [0, 0]}                 # muted? -> [peers, messages]
            for k in arch:
                u = self.unread(k)
                if u:
                    c = cnt[self.dialogs[k]['mute_until'] > time.time()]
                    c[0] += 1
                    c[1] += u
            dialogs.insert(0, {'_': 'dialogFolder', 'folder': {'_': 'folder', 'id': 1, 'title': 'Archive'},
                               'peer': self.peer_tl(ak), 'top_message': self.top_of(ak)['id'],
                               'unread_muted_peers_count': cnt[True][0], 'unread_unmuted_peers_count': cnt[False][0],
                               'unread_muted_messages_count': cnt[True][1], 'unread_unmuted_messages_count': cnt[False][1]})
            tops.append(self.top_of(ak))
            more_users, more_chats = self.entities([ak])
            chats += more_chats
            users += more_users
        res = {'_': 'messages.dialogsSlice' if total is not None and total > len(keys) else 'messages.dialogs',
               'dialogs': dialogs, 'messages': tops, 'chats': chats, 'users': users}
        if res['_'] == 'messages.dialogsSlice':
            res['count'] = total
        return res

    def history_obj(self, key, page, total):
        users, chats = self.entities([key], extra_users=[self.me] if self.me else [])
        for m in page:
            f = m.get('from_id')
            if f and f['_'] == 'peerUser' and f['user_id'] in self.users and f['user_id'] != key[1]:
                users.append(self.user_tl(f['user_id']))
        users = list({u['id']: u for u in users}.values())
        if key[0] == 'channel':
            return {'_': 'messages.channelMessages', 'pts': self.chpts[key[1]], 'count': total, 'messages': page,
                    'topics': [], 'chats': chats, 'users': users}
        if self.history_slice or total > len(page):
            return {'_': 'messages.messagesSlice', 'count': total, 'messages': page, 'topics': [], 'chats': chats,
                    'users': users}
        return {'_': 'messages.messages', 'messages': page, 'topics': [], 'chats': chats, 'users': users}


def make_server(rsa):
    api_id = 1000000 + int.from_bytes(os.urandom(2), 'big')
    s = ChatsServer(rsa, api_id, os.urandom(16).hex())
    return s


if __name__ == '__main__':
    import tempfile
    tmp = tempfile.mkdtemp()
    rsa = ms.make_rsa_key(tmp)
    srv = make_server(rsa)
    srv.account()
    print('base port', srv.start(), 'keyfile', rsa['keyfile'], flush=True)
    while True:
        time.sleep(1)
