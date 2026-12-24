# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Polls for the fake server of the chat tests (tests/chats_server.py), used by tests/test_polls.py. The server keeps who
voted what; every answer is built from that."""
import time

import chats_server as cs


def twe(text):
    return {'_': 'textWithEntities', 'text': text, 'entities': []}


def state(srv, pid):
    return srv.polls[pid]


def poll_tl(st):
    p = {'_': 'poll', 'id': st['id'], 'hash': st['hash'], 'question': twe(st['question']),
         'answers': [{'_': 'pollAnswer', 'text': twe(t), 'option': o} for t, o in st['answers']]}
    for f in ('closed', 'public_voters', 'multiple_choice', 'quiz', 'revoting_disabled', 'hide_results_until_close'):
        if st.get(f):
            p[f] = True
    if st.get('close_date'):
        p['close_date'] = st['close_date']
    return p


def results_tl(srv, st, min_=False):
    mine = st['votes'].get(srv.me, [])
    res = {'_': 'pollResults', 'total_voters': len(st['votes'])}
    if min_:
        res['min'] = True
    if st.get('hide_results_until_close') and not st.get('closed'):
        if mine:
            res['results'] = [{'_': 'pollAnswerVoters', 'option': o, 'chosen': True} for o in mine]
        return res
    out = []
    for _, o in st['answers']:
        r = {'_': 'pollAnswerVoters', 'option': o, 'voters': sum(o in v for v in st['votes'].values()), 'recent_voters': []}
        if not min_:
            if o in mine:
                r['chosen'] = True
            if st.get('quiz') and (mine or st.get('closed')) and o in st['correct']:
                r['correct'] = True
        out.append(r)
    res['results'] = out
    if st.get('quiz') and st.get('solution') and (mine or st.get('closed')):
        res['solution'], res['solution_entities'] = st['solution'], []
    return res


def media_tl(srv, st):
    return {'_': 'messageMediaPoll', 'poll': poll_tl(st), 'results': results_tl(srv, st)}


def new_state(srv, question, texts, **kw):
    pid = srv.poll_next = srv.poll_next + 1
    st = {'id': pid, 'hash': pid * 7, 'question': question, 'answers': [(t, bytes([48 + i])) for i, t in enumerate(texts)],
          'votes': {}, 'correct': [], 'solution': None}
    st.update(kw)
    st['votes'] = {u: [bytes([48 + i]) for i in idx] for u, idx in kw.get('votes', {}).items()}
    st['correct'] = [bytes([48 + i]) for i in kw.get('correct', [])]
    srv.polls[pid] = st
    return st


def add_poll(srv, key, question, texts, msg_kw=None, **kw):
    st = new_state(srv, question, texts, **kw)
    m = srv.add_message(key, '', media=media_tl(srv, st), **dict({'push': False}, **(msg_kw or {})))
    st['at'] = (key, m['id'])
    return m, st


def poll_update(srv, st, min_=False, with_poll=False, with_peer=False):
    u = {'_': 'updateMessagePoll', 'poll_id': st['id'], 'results': results_tl(srv, st, min_)}
    if with_poll:
        u['poll'] = poll_tl(st)
    if with_peer:
        u['peer'], u['msg_id'] = srv.peer_tl(st['at'][0]), st['at'][1]
    return u


def push_update(srv, st, **kw):
    refresh_message(srv, st)
    srv.push_updates(srv.wrap_updates([poll_update(srv, st, **kw)], [st['at'][0]]))


def refresh_message(srv, st):
    key, mid = st['at']
    for m in srv.msgs[key]:
        if m['id'] == mid:
            m['media'] = media_tl(srv, st)


def find(self, q, field):
    self.need_auth()
    srv = self.srv
    key = self.resolve(q['peer'])
    m = self.find_msg(key, q[field]) if key is not None else None
    if m is None or (m.get('media') or {}).get('_') != 'messageMediaPoll':
        raise cs.RpcError(400, 'MESSAGE_ID_INVALID')
    return srv, key, m, state(srv, m['media']['poll']['id'])


def m_sendVote(self, q):
    srv, key, m, st = find(self, q, 'msg_id')
    opts = [bytes(o) for o in q['options']]
    srv.poll_calls.append(('vote', key, q['msg_id'], opts))
    if srv.vote_error:
        raise cs.RpcError(400, srv.vote_error)
    if st.get('closed'):
        raise cs.RpcError(400, 'MESSAGE_POLL_CLOSED')
    if any(o not in [a[1] for a in st['answers']] for o in opts) or (len(opts) > 1 and not st.get('multiple_choice')):
        raise cs.RpcError(400, 'OPTION_INVALID')
    had = srv.me in st['votes']
    if had and (st.get('quiz') or st.get('revoting_disabled') and not opts):
        raise cs.RpcError(400, 'REVOTE_NOT_ALLOWED')
    if opts:
        st['votes'][srv.me] = opts
    elif had:
        del st['votes'][srv.me]
    else:
        raise cs.RpcError(400, 'MESSAGE_NOT_MODIFIED')
    refresh_message(srv, st)
    return srv.wrap_updates([poll_update(srv, st)], [key])


def m_getPollResults(self, q):
    srv, key, m, st = find(self, q, 'msg_id')
    srv.poll_calls.append(('results', key, q['msg_id'], q['poll_hash']))
    refresh_message(srv, st)
    return srv.wrap_updates([poll_update(srv, st, with_poll=q['poll_hash'] != st['hash'] or st.get('closed', False))], [key])


def m_getPollVotes(self, q):
    srv, key, m, st = find(self, q, 'id')
    if not st.get('public_voters'):
        raise cs.RpcError(403, 'BROADCAST_PUBLIC_VOTERS_FORBIDDEN')
    opt = bytes(q['option'])
    who = sorted(u for u, v in st['votes'].items() if opt in v)
    off = q.get('offset') or ''
    off = int(off.decode() if isinstance(off, bytes) else off or 0)
    page = who[off:off + srv.votes_page]
    srv.poll_calls.append(('votes', key, q['id'], opt, off))
    users, chats = srv.entities([('user', u) for u in page])
    res = {'_': 'messages.votesList', 'count': len(who), 'chats': chats, 'users': users,
           'votes': [{'_': 'messagePeerVote', 'peer': {'_': 'peerUser', 'user_id': u}, 'option': opt, 'date': 1700000000}
                     for u in page]}
    if off + len(page) < len(who):
        res['next_offset'] = str(off + len(page))
    return res


def text_of(v):
    t = v['text']
    return t.decode() if isinstance(t, bytes) else t


def create(self, q):
    self.need_auth()
    srv = self.srv
    key = self.resolve(q['peer'])
    media, rid = q['media'], q['random_id']
    p = media['poll']
    srv.sent_random_ids.append(rid)
    srv.poll_calls.append(('new', key, media, q.get('reply_to')))
    if srv.media_errors:
        raise cs.RpcError(400, srv.media_errors.pop(0))
    if rid in srv.random_seen:
        raise cs.RpcError(500, 'RANDOM_ID_DUPLICATE')
    if any(a['_'] != 'inputPollAnswer' for a in p['answers']) or p['id'] or q['message'] not in ('', b''):
        srv.violation('sendMedia: bad poll %r' % p)
    if key[0] == 'channel' and srv.channels[key[1]]['broadcast'] and p.get('public_voters'):
        raise cs.RpcError(400, 'BROADCAST_PUBLIC_VOTERS_FORBIDDEN')
    sol = media.get('solution')
    st = new_state(srv, text_of(p['question']), [text_of(a['text']) for a in p['answers']],
                   public_voters=p.get('public_voters'), multiple_choice=p.get('multiple_choice'), quiz=p.get('quiz'),
                   correct=media.get('correct_answers') or [],
                   solution=sol.decode() if isinstance(sol, bytes) else sol)
    rh = self.reply_header(key, q)
    m = srv.add_message(key, '', out=True, push=False, date=int(time.time()), media=media_tl(srv, st),
                        extra={'reply_to': rh} if rh else None)
    st['at'] = (key, m['id'])
    srv.random_seen[rid] = (key, m['id'])
    return srv.wrap_updates([{'_': 'updateMessageID', 'id': m['id'], 'random_id': rid}, srv.update_for_message(key, m)], [key])


def stop(self, q):
    srv, key, m, st = find(self, q, 'id')
    media = q['media']
    p = media['poll']
    srv.poll_calls.append(('stop', key, q['id'], media))
    if not m.get('out'):
        raise cs.RpcError(403, 'MESSAGE_AUTHOR_REQUIRED')
    if p['id'] != st['id'] or not p.get('closed') or [bytes(a['option']) for a in p['answers']] != [a[1] for a in st['answers']]:
        raise cs.RpcError(400, 'MEDIA_INVALID')
    st['closed'] = True
    m['media'] = media_tl(srv, st)
    m['edit_date'] = srv.next_date()
    m['edit_hide'] = True
    if key[0] == 'channel':
        srv.chpts[key[1]] += 1
    else:
        srv.pts += 1
    return srv.wrap_updates([srv.update_for_message(key, m, edit=True)], [key])


def install():
    send, edit = cs.ChatConn.m_messages_sendMedia, cs.ChatConn.m_messages_editMessage

    def send_media(self, q):
        return create(self, q) if q['media']['_'] == 'inputMediaPoll' else send(self, q)

    def edit_message(self, q):
        if (q.get('media') or {}).get('_') == 'inputMediaPoll':
            return stop(self, q)
        return edit(self, q)

    cs.ChatConn.m_messages_sendMedia = send_media
    cs.ChatConn.m_messages_editMessage = edit_message
    for name, fn in (('m_messages_sendVote', m_sendVote), ('m_messages_getPollResults', m_getPollResults),
                     ('m_messages_getPollVotes', m_getPollVotes)):
        assert not hasattr(cs.ChatConn, name), name
        setattr(cs.ChatConn, name, fn)
    cs.ChatsServer.vote_error = None
    cs.ChatsServer.votes_page = 50
    cs.ChatsServer.poll_next = 9000
