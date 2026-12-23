#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""End-to-end tests of core/tgl_groups.c through `build/tgl_login repl` and the fake server (tests/groups_server.py).
Usage: python3 tests/test_groups.py [-v] [-k substring] (as tests/test_chats.py, whose harness it uses)."""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_chats as tc  # noqa: E402
import groups_server  # noqa: E402,F401
from test_chats import U, G, C, Res, events_of  # noqa: E402

tc.SCENARIOS[:] = []
scenario = tc.scenario

# a minimal JPEG the sanitizer accepts, with an EXIF segment that must not reach the server
JPEG = (b'\xff\xd8' + b'\xff\xe1\x00\x0aExifGPSx' + b'\xff\xc0\x00\x0b\x08\x00\x40\x00\x40\x01\x01\x11\x00'
        + b'\xff\xda\x00\x08\x01\x01\x00\x00\x3f\x00' + b'\x12\x34\x56' + b'\xff\xd9')


def setup(t, n=4):
    srv = t.server()
    keys = tc.fill_users(srv, n)
    return srv, keys


def g(c, line):
    r = c.cmd('g ' + line)
    return r.kv('G '), r


def rc(c, line):
    return int(g(c, line)[0].get('rc', 999))


def missing(r):
    return [m['id'] for m in Res.rows(r.lines, 'MISSING')]


def rights(c, peer):
    return {k: int(v) for k, v in c.cmd('g rights ' + peer).kv('RIGHTS ').items()}


def members(c, peer, offset=0, q=''):
    r = c.cmd('g members %s %d %s' % (peer, offset, q))
    return r.kv('MEMBERS '), Res.rows(r.lines, 'MEMBER')


def dialog(c, peer):
    c.cmd('sync')
    for d in c.cmd('dialogs').dialogs():
        if d['peer'] == peer:
            return d
    return None


def calls(srv, what):
    return [x for x in srv.__dict__.get('gcalls', []) if x[0] == what]


@scenario('create_group_privacy_and_link')
def sc_create_group(t):
    srv, keys = setup(t)
    srv.privacy = {5001}
    c = t.start()
    kv, r = g(c, 'create 5000,5001 Weekend trip')
    t.eq(kv['rc'], '0', 'created')
    t.eq(missing(r), [5001], 'who could not be added')
    peer = kv['peer']
    t.check(dialog(c, peer) is not None and dialog(c, peer)['title'] == 'Weekend trip', 'the group is in the list')
    t.eq(rights(c, peer.replace(':', ' '))['creator'], 1, 'we own it')
    kv, _ = g(c, 'link ' + peer.replace(':', ' '))
    t.check(kv.get('link', '').startswith('https://t.me/+'), 'an invite link for those left out: %r' % kv)


@scenario('create_channel_public_name')
def sc_create_channel(t):
    srv, keys = setup(t)
    srv.users[5000]['username'] = 'takenname'
    c = t.start()
    t.eq(g(c, 'checkname none 1 ab')[0]['rc'], '-60', 'too short: refused without a request')
    t.eq(g(c, 'checkname none 1 takenname')[0]['v'], '0', 'taken')
    t.eq(g(c, 'checkname none 1 freename')[0]['v'], '1', 'free')
    t.eq(len(calls(srv, 'checkUsername')), 2, 'bad names are not sent')
    kv, _ = g(c, 'channel News|All the news')
    t.eq(kv['rc'], '0', 'channel created')
    peer = kv['peer'].replace(':', ' ')
    t.eq(rc(c, 'setname %s freename' % peer), 0, 'made public')
    c.cmd('sync')
    r = rights(c, peer)
    t.eq((r['broadcast'], r['public'], r['delete'], r['leave']), (1, 1, 1, 0), 'owner of a public channel')
    t.eq(calls(srv, 'createChannel')[0][1:], ('News', 'All the news'), 'name and description')


@scenario('manage_basic_group')
def sc_manage_group(t):
    srv, keys = setup(t, 6)
    srv.add_chat(700, 'Team', participants=3, creator=True, member_ids=[srv.me, 5000, 5001], roles={srv.me: 'creator'})
    srv.add_message(G(700), 'hi', push=False, from_id=5000)
    c = t.start()
    t.eq(rc(c, 'title group 700 Better team'), 0, 'rename')
    t.eq(rc(c, 'about group 700 Who we are'), 0, 'description')
    t.eq(rc(c, 'about group 700 Who we are'), 0, 'unchanged description is a success')
    path = tc.fpath(t, 'a.jpg')
    with open(path, 'wb') as f:
        f.write(JPEG)
    t.eq(rc(c, 'photo group 700 ' + path), 0, 'picture')
    sent = srv.chat_photos[0][1]
    t.check(b'Exif' not in sent and sent[:2] == b'\xff\xd8', 'picture sent without metadata')
    srv.privacy = {5003}
    kv, r = g(c, 'add group 700 5002,5003,5000')
    t.eq((kv['rc'], missing(r)), ('0', [5003]), 'added, one refused by privacy, one already in')
    m, rows = members(c, 'group 700')
    t.eq((m['rc'], m['total']), ('0', '4'), 'member list: %r' % m)
    t.eq([x['role'] for x in rows if x['self']], [2], 'we are the creator')
    m, rows = members(c, 'group 700', 0, 'user2')
    t.eq([x['id'] for x in rows], [5002], 'search')
    t.eq(rc(c, 'admin group 700 5000 1'), 0, 'make admin')
    t.eq([x['role'] for x in members(c, 'group 700')[1] if x['id'] == 5000], [1], 'shown as admin')
    t.eq(rc(c, 'admin group 700 5000 0'), 0, 'remove admin')
    t.eq(rc(c, 'remove group 700 5001'), 0, 'remove a member')
    t.check(5001 not in srv.chats[700]['member_ids'], 'gone on the server')
    t.eq(dialog(c, 'group:700')['title'], 'Better team', 'new title in the list')
    t.eq(rc(c, 'leave group 700'), 0, 'leave')
    t.check(dialog(c, 'group:700') is None, 'the chat left the list')
    t.eq(len(calls(srv, 'deleteHistory')), 1, 'and its history, for us')


@scenario('manage_supergroup_rights_paging')
def sc_manage_super(t):
    srv, keys = setup(t, 3)
    ids = []
    for i in range(120):
        srv.add_user(8000 + i, 'Member%d' % i)
        ids.append(8000 + i)
    srv.add_channel(800, 'Big', creator=False, admin_rights={'ban_users': True, 'add_admins': True}, member_ids=ids,
                    default_banned={'change_info': True, 'invite_users': True})
    srv.add_message(C(800), 'hi', push=False, from_id=8000)
    srv.add_channel(801, 'Plain', member_ids=ids[:3])
    srv.add_message(C(801), 'hi', push=False, from_id=8000)
    c = t.start()
    r = rights(c, 'channel 800')
    t.eq((r['edit'], r['add'], r['invite'], r['remove'], r['promote'], r['delete'], r['leave']), (0, 0, 0, 1, 1, 0, 1),
         'only what our rights allow')
    r = rights(c, 'channel 801')
    t.eq((r['edit'], r['add'], r['invite'], r['remove'], r['promote']), (1, 1, 0, 0, 0), 'plain member of an open group')
    m, rows = members(c, 'channel 800')
    t.eq((m['n'], m['next'], m['more'], m['total']), ('50', '50', '1', '120'), 'first page')
    m, rows = members(c, 'channel 800', 100)
    t.eq((m['n'], m['more'], rows[0]['id']), ('20', '0', 8100), 'last page')
    t.eq(members(c, 'channel 800', 0, 'member119')[1][0]['id'], 8119, 'server search')
    t.eq(rc(c, 'remove channel 800 8001'), 0, 'remove')
    t.eq([x[3] for x in calls(srv, 'editBanned')], [True, False], 'banned, then unbanned: can be added again')
    t.eq(rc(c, 'admin channel 800 8002 24'), 0, 'promote')
    t.eq(calls(srv, 'editAdmin')[-1][3], ['ban_users', 'delete_messages'], 'the chosen rights only')
    t.eq([(x['role'], x['adm']) for x in members(c, 'channel 800')[1] if x['id'] == 8002], [(1, 24)], 'listed with them')
    srv.gerrors = {'editAdmin': 'FLOOD_WAIT_30'}
    t.eq(rc(c, 'admin channel 800 8002 0'), -8, 'flood wait is reported')
    t.eq(c.cmd('sync').rc('SYNC'), 0, 'and does not freeze the chats')
    t.eq(rc(c, 'leave channel 801'), 0, 'leave')
    t.check(dialog(c, 'channel:801') is None, 'left chat gone')


@scenario('delete_owner_and_migration')
def sc_delete_migrate(t):
    srv, keys = setup(t)
    srv.add_channel(800, 'Mine', broadcast=True, creator=True)
    srv.add_message(C(800), 'post', push=False)
    srv.add_chat(700, 'Old', creator=True, member_ids=[srv.me])
    srv.add_message(G(700), 'hi', push=False, from_id=5000)
    c = t.start()
    t.eq(rc(c, 'delete channel 800'), 0, 'delete')
    t.check(dialog(c, 'channel:800') is None, 'deleted channel gone')
    srv.add_channel(900, 'Old', creator=True)
    srv.chats[700].update(deactivated=True, migrated_to=900)
    srv.push_updates(srv.wrap_updates([{'_': 'updateChat', 'chat_id': 700}], [G(700), C(900)]))
    c.cmd('poll 300')
    r = rights(c, 'group 700')
    t.eq((r['migrated'], r['member']), (900, 0), 'the supergroup it became is known')


@scenario('invite_parse')
def sc_parse(t):
    srv, keys = setup(t, 1)
    c = t.start()
    for url, h in (('https://t.me/+AbC-_1x', 'AbC-_1x'), ('t.me/joinchat/XyZ9', 'XyZ9'), ('tg://join?invite=Q1w', 'Q1w'),
                   ('http://telegram.me/+abc?x=1', 'abc'), ('https://t.me/+393331234567', None), ('https://t.me/durov', None),
                   ('https://example.com/+abc', None), ('t.me/+', None), ('t.me/+a%20b', None), ('t.me.evil/+abc', None)):
        kv = c.cmd('g parse ' + url).kv('PARSE ')
        t.eq(kv.get('hash') if kv['ok'] == '1' else None, h, url)


@scenario('invite_join_revoke_public')
def sc_invites(t):
    srv, keys = setup(t)
    ph = srv.add_photo(dc=2)
    srv.add_channel(800, 'Secret club', left=True, participants=42)
    srv.add_channel(801, 'Gated', left=True)
    srv.add_channel(802, 'Public', broadcast=True, left=True, username='publicnews')
    srv.invites = {'aaa': {'key': C(800), 'photo': ph}, 'bbb': {'key': C(801), 'request': True}}
    srv.add_chat(700, 'Mine', creator=True, member_ids=[srv.me], invite='https://t.me/+oldlink')
    srv.add_message(G(700), 'hi', push=False, from_id=5000)
    c = t.start()
    r = c.cmd('g check aaa')
    kv = r.kv('INVITE ')
    t.eq((kv['rc'], kv['already'], kv['members'], kv['request']), ('0', '0', '42', '0'), 'preview')
    t.check(kv['photo'] != '0' and r.kv('PREVIEWREF ').get('rc') == '0', 'preview picture can be downloaded')
    t.eq(len(calls(srv, 'importInvite')), 0, 'checking does not join')
    kv, _ = g(c, 'import aaa')
    t.eq((kv['rc'], kv['peer']), ('0', 'channel:800'), 'joined after confirmation')
    t.eq(c.cmd('g check aaa').kv('INVITE ')['already'], '1', 'now a member')
    t.eq(c.cmd('g check bbb').kv('INVITE ')['request'], '1', 'needs approval')
    t.eq(rc(c, 'import bbb'), -61, 'request sent')
    t.check(int(c.cmd('g check zzz').kv('INVITE ')['rc']) == -8, 'expired link: a server error')
    t.eq(c.cmd('resolve publicnews').rc('RESOLVE'), 0, 'resolve the public channel')
    t.eq(rights(c, 'channel 802')['member'], 0, 'not in it yet')
    t.eq(rc(c, 'join channel 802'), 0, 'join')
    c.cmd('sync')
    t.eq(rights(c, 'channel 802')['member'], 1, 'in')
    t.eq(rc(c, 'leave channel 802'), 0, 'leave')
    c.cmd('profile group 700')
    t.eq(g(c, 'link group 700')[0]['link'], 'https://t.me/+oldlink', 'the main link of the profile')
    kv, _ = g(c, 'revoke group 700 https://t.me/+oldlink')
    t.check(kv['rc'] == '0' and kv['link'].startswith('https://t.me/+Link'), 'revoked, replaced: %r' % kv)
    t.eq(rc(c, 'sendlink user 5000 ' + kv['link']), 0, 'shared by message')
    t.eq(srv.msgs[U(5000)][-1]['message'], kv['link'], 'arrived')


@scenario('mentions_badge_jump_read')
def sc_mentions(t):
    srv, keys = setup(t)
    srv.add_chat(700, 'Team', member_ids=[srv.me, 5000])
    srv.add_message(G(700), 'old @me', push=False, from_id=5000, extra={'mentioned': True, 'media_unread': True})
    srv.add_channel(800, 'Super')
    srv.add_message(C(800), 'hi', push=False, from_id=5000)
    srv.dialogs[G(700)]['mute_until'] = int(time.time()) + 3600
    c = t.start()
    t.eq(dialog(c, 'group:700')['mentions'], 1, 'badge from the list')
    events_of(c)
    m2 = srv.new_message(G(700), 'again @me', from_id=5000, style='updates', extra={'mentioned': True, 'media_unread': True})
    srv.new_message(C(800), 'ping @me', from_id=5000, extra={'mentioned': True, 'media_unread': True})
    c.cmd('poll 500')
    t.eq(dialog(c, 'group:700')['mentions'], 2, 'live update counts')
    t.eq(dialog(c, 'channel:800')['mentions'], 1, 'supergroup too')
    t.check(all(e['peer'] != 'group:700' for e in events_of(c)[1]), 'a muted group stays silent')
    kv, _ = g(c, 'nextmention group 700')
    first = srv.msgs[G(700)][0]['id']
    t.eq(int(kv['v']), first, 'the oldest unread mention')
    t.eq(rc(c, 'readmention group 700 %d' % first), 0, 'read it')
    t.eq(dialog(c, 'group:700')['mentions'], 1, 'one less')
    t.eq(int(g(c, 'nextmention group 700')[0]['v']), m2['id'], 'then the next')
    kv, _ = g(c, 'nextmention channel 800')
    t.eq(rc(c, 'readmention channel 800 %s' % kv['v']), 0, 'channel read')
    t.eq(dialog(c, 'channel:800')['mentions'], 0, 'cleared')
    t.eq(rc(c, 'clearmentions group 700'), 0, 'mark all read')
    t.eq(dialog(c, 'group:700')['mentions'], 0, 'none')
    t.eq(int(g(c, 'nextmention group 700')[0]['v']), 0, 'nothing left')


if __name__ == '__main__':
    sys.exit(tc.main())
