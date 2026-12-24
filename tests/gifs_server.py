# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Saved GIFs and the GIF bot for the fake server of the chat tests (tests/chats_server.py), used by tests/test_gifs.py.
Written from the public documentation (core.telegram.org/api/gifs, /bots/inline)."""
import re
import time

import chats_server as cs

BOT = 6000


def gif_tl(srv, doc):
    d = srv.video_tl(doc)
    if doc.get('gif'):
        d['attributes'].append({'_': 'documentAttributeAnimated'})
    return d


def result(srv, rid, e):
    """e: a GIF document of the server, or a ready BotInlineResult (to lie with)."""
    if '_' in e:
        return e
    return {'_': 'botInlineMediaResult', 'id': rid, 'type': 'gif', 'document': gif_tl(srv, e),
            'send_message': {'_': 'botInlineMessageMediaAuto', 'message': ''}}


def web_result(rid):
    return {'_': 'botInlineResult', 'id': rid, 'type': 'gif', 'url': 'http://example.invalid/a.gif',
            'send_message': {'_': 'botInlineMessageMediaAuto', 'message': ''}}


def doc_of(srv, idoc):
    doc = srv.docs.get(idoc.get('id')) if idoc['_'] == 'inputDocument' else None
    if doc is None or doc['access_hash'] != idoc['access_hash']:
        raise cs.RpcError(400, 'MEDIA_INVALID')
    if idoc['file_reference'] != doc['ref']:
        raise cs.RpcError(400, 'FILE_REFERENCE_EXPIRED')
    return doc


def saved_hash(srv):
    h = 7
    for d in srv.saved:
        h = (h * 31 + d['id']) % (2 ** 62)
    return h


def m_getSavedGifs(self, q):
    self.need_auth()
    srv = self.srv
    srv.gif_calls.append(('saved', q['hash']))
    if srv.saved_mutate:
        return srv.saved_mutate()
    if q['hash'] == saved_hash(srv) and q['hash']:
        return {'_': 'messages.savedGifsNotModified'}
    return {'_': 'messages.savedGifs', 'hash': saved_hash(srv), 'gifs': [gif_tl(srv, d) for d in srv.saved]}


def m_saveGif(self, q):
    self.need_auth()
    srv = self.srv
    doc = doc_of(srv, q['id'])
    srv.gif_calls.append(('save', doc['id'], bool(q['unsave'])))
    if doc in srv.saved:
        srv.saved.remove(doc)
    if not q['unsave']:
        srv.saved.insert(0, doc)
    return True


def m_getInlineBotResults(self, q):
    self.need_auth()
    srv = self.srv
    bot = q['bot']
    if bot['_'] != 'inputUser' or bot['user_id'] != BOT or bot['access_hash'] != srv.users[BOT]['access_hash']:
        srv.violation('getInlineBotResults: bot %r' % bot)
    if q.get('geo_point') is not None:
        srv.violation('getInlineBotResults: a location must never be sent')
    key = self.resolve(q['peer'])
    query, offset = q['query'], q['offset']
    srv.gif_calls.append(('search', key, query, offset))
    if srv.search_error:
        raise cs.RpcError(400, srv.search_error)
    if srv.search_mutate:
        return srv.search_mutate(query, offset)
    entries = srv.results.get(query, [])
    at = int(offset or 0)
    page = entries[at:at + srv.page_size]
    srv.qid += 1
    res = []
    for i, e in enumerate(page):
        r = result(srv, 'r%d_%d' % (at, i), e)
        res.append(r)
        if r['_'] == 'botInlineMediaResult' and 'document' in r:
            srv.queries.setdefault(srv.qid, {})[r['id']] = r['document']['id']
    o = {'_': 'messages.botResults', 'gallery': True, 'query_id': srv.qid, 'results': res, 'cache_time': srv.cache_time,
         'users': [srv.user_tl(BOT)]}
    if at + srv.page_size < len(entries):
        o['next_offset'] = str(at + srv.page_size)
    return o


def post(conn, q, key, doc, rid):
    srv = conn.srv
    rh = conn.reply_header(key, q)
    if rid in srv.random_seen:
        raise cs.RpcError(500, 'RANDOM_ID_DUPLICATE')
    srv.random_seen[rid] = None
    m = srv.add_gif_message(key, doc, out=True, push=False, date=int(time.time()), extra={'reply_to': rh} if rh else None)
    srv.random_seen[rid] = (key, m['id'])
    upd = srv.update_for_message(key, m)
    return srv.wrap_updates([{'_': 'updateMessageID', 'id': m['id'], 'random_id': rid}, upd], [key])


def m_sendInlineBotResult(self, q):
    self.need_auth()
    srv = self.srv
    key = self.resolve(q['peer'])
    rid = q['random_id']
    srv.gif_sends.append(('inline', key, rid, q['query_id'], q['id'], bool(q.get('hide_via')), bool(q.get('silent')), q.get('reply_to')))
    for bad in ('schedule_date', 'send_as', 'clear_draft'):
        if q.get(bad) is not None:
            srv.violation('sendInlineBotResult: unexpected field %s' % bad)
    if srv.inline_errors:
        raise cs.RpcError(400, srv.inline_errors.pop(0))
    did = srv.queries.get(q['query_id'], {}).get(q['id'])
    if did is None:
        raise cs.RpcError(400, 'QUERY_ID_INVALID')
    return post(self, q, key, srv.docs[did], rid)


def install():
    media0, resolve0 = cs.ChatConn.m_messages_sendMedia, cs.ChatConn.m_contacts_resolveUsername

    def sendMedia(self, q):
        srv = self.srv
        media = q['media']
        if media['_'] != 'inputMediaDocument' or not srv.docs.get(media['id'].get('id'), {}).get('gif'):
            return media0(self, q)
        self.need_auth()
        key = self.resolve(q['peer'])
        extra = [k for k in media if k not in ('_', 'id', 'flags') and media[k] not in (None, False)]
        if extra or q['message'] != '':
            srv.violation('sendMedia: GIF with extra fields %s / text %r' % (extra, q['message']))
        rid = q['random_id']
        srv.gif_sends.append(('media', key, rid, media['id']['id'], bool(q.get('silent')), q.get('reply_to')))
        if srv.media_errors:
            raise cs.RpcError(400, srv.media_errors.pop(0))
        return post(self, q, key, doc_of(srv, media['id']), rid)

    def resolveUsername(self, q):
        srv = self.srv
        if q['username'] == 'gif':                       # a three letter name the usual rule would refuse
            self.need_auth()
            srv.gif_calls.append(('resolve', 'gif'))
            if srv.bot_missing:
                raise cs.RpcError(400, 'USERNAME_NOT_OCCUPIED')
            users, chats = srv.entities([('user', BOT)])
            return {'_': 'contacts.resolvedPeer', 'peer': srv.peer_tl(('user', BOT)), 'chats': chats, 'users': users}
        return resolve0(self, q)

    cs.ChatConn.m_messages_sendMedia = sendMedia
    cs.ChatConn.m_contacts_resolveUsername = resolveUsername
    cs.ChatConn.m_messages_getSavedGifs = m_getSavedGifs
    cs.ChatConn.m_messages_saveGif = m_saveGif
    cs.ChatConn.m_messages_getInlineBotResults = m_getInlineBotResults
    cs.ChatConn.m_messages_sendInlineBotResult = m_sendInlineBotResult


def setup(srv):
    srv.add_user(BOT, 'GIF', None, 'gif', bot=True)
    srv.saved, srv.results, srv.queries, srv.gif_calls, srv.gif_sends, srv.inline_errors = [], {}, {}, [], [], []
    srv.qid, srv.page_size, srv.cache_time = 1000, 3, 300
    srv.search_error = srv.search_mutate = srv.saved_mutate = None
    srv.bot_missing = False


def new_gif(srv, thumb=None, **kw):
    return srv.add_gif(thumbs={'m': thumb} if thumb else {}, **kw)
