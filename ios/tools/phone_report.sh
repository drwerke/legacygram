#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
# Reads from a jailbroken phone what is needed to understand why notifications do not appear, and prints a short report.
# Usage: ios/tools/phone_report.sh root@ADDRESS        (asks for the phone's password once; changes nothing on the phone)
#
# Private by construction: the files are read in memory and only these facts are printed: the counters of the Diagnostics screen,
# the iOS version, the crash reports of Legacygram (reason and stack addresses), and whether iOS knows the app as a source of
# notifications. No message, name, number, key, nor anything about other apps.
[ -n "$1" ] || { echo "usage: $0 root@PHONE_ADDRESS"; exit 2; }
HERE=$(cd "$(dirname "$0")" && pwd)
ssh $TGL_SSH_OPTS -o HostKeyAlgorithms=+ssh-rsa -o KexAlgorithms=+diffie-hellman-group14-sha1,diffie-hellman-group1-sha1 "$1" '
cd / && tar cf - $(ls -d \
  System/Library/CoreServices/SystemVersion.plist \
  Applications/Legacygram.app/Info.plist \
  var/mobile/Applications/*/Legacygram.app/Info.plist \
  var/mobile/Applications/*/Library/Preferences/org.legacygram.app.plist \
  var/mobile/Library/SpringBoard/applicationstate.plist \
  var/mobile/Library/Preferences/org.legacygram.app.plist \
  var/mobile/Library/Caches/com.apple.mobile.installation.plist \
  var/mobile/Library/Preferences/com.apple.springboard.plist \
  Applications/TGL6.app/Info.plist \
  var/mobile/Library/BulletinBoard/*.plist \
  var/mobile/Library/Logs/CrashReporter/*egacygram* \
  var/logs/CrashReporter/*egacygram* \
  var/mobile/Library/Logs/CrashReporter/LowMemory* 2>/dev/null | tail -n 60) 2>/dev/null' | python3 -I "$HERE/phone_report.py"
