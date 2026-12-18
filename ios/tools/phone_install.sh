#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
# Installs ios/prova/Legacygram.app on a jailbroken phone as a USER app (needs AppSync Unified) and prints the report.
# Usage: ios/tools/phone_install.sh root@ADDRESS          (the password is asked once)
#        TGL_SOCK=/path/of/an/open/ssh/ControlPath ios/tools/phone_install.sh root@ADDRESS     (no password)
#
# Why not /Applications: iOS 6 never shows notifications of system apps that are not its own (SBPushStore skips them).
# A copy left in /Applications is moved aside first and put back if the installation fails. The login is in the Keychain and
# survives; the chat cache and the settings belong to the new place and start empty the first time.
[ -n "$1" ] || { echo "usage: $0 root@PHONE_ADDRESS"; exit 2; }
HERE=$(cd "$(dirname "$0")" && pwd); ROOT="$HERE/../.."
APP="$HERE/../prova/Legacygram.app"; TOOL="$ROOT/build/lginstall/lginstall"
[ -x "$APP/Legacygram" ] && [ -x "$TOOL" ] || { echo "missing $APP or $TOOL"; exit 1; }
DIR=$(mktemp -d) || exit 1
OPTS="-o HostKeyAlgorithms=+ssh-rsa -o KexAlgorithms=+diffie-hellman-group14-sha1,diffie-hellman-group1-sha1"
if [ -n "$TGL_SOCK" ]; then
    TGL_SSH_OPTS="-o ControlPath=$TGL_SOCK -o BatchMode=yes"
    trap 'rm -rf "$DIR"' EXIT
else
    TGL_SSH_OPTS="-o ControlPath=$DIR/c"
    trap 'ssh $TGL_SSH_OPTS -O exit "$1" 2>/dev/null; rm -rf "$DIR"' EXIT
    ssh $OPTS $TGL_SSH_OPTS -o ControlMaster=yes -o ControlPersist=yes -o ConnectTimeout=15 -fN "$1" || { echo "connection failed"; exit 1; }
fi
export TGL_SSH_OPTS
mkdir "$DIR/Payload" && cp -R "$APP" "$DIR/Payload/" && (cd "$DIR" && zip -qry lg.ipa Payload) || { echo "package not created"; exit 1; }
scp -q -O $OPTS $TGL_SSH_OPTS "$DIR/lg.ipa" "$TOOL" "$1:/var/tmp/" || { echo "copy failed"; exit 1; }
C=/var/mobile/Library/Caches/com.apple.mobile.installation.plist
# Once only, for a copy still in /Applications: installd refuses to "upgrade a system application", so the copy is moved aside
# (kept in /var/root until the user app works) and its entry removed from installd's cache, edited here on the PC.
if ssh $OPTS $TGL_SSH_OPTS "$1" 'test -d /Applications/Legacygram.app'; then
    echo "first install as a normal app: removing the system copy"
    ssh $OPTS $TGL_SSH_OPTS "$1" 'killall Legacygram 2>/dev/null; rm -rf /var/root/Legacygram.app.old
mv /Applications/Legacygram.app /var/root/Legacygram.app.old && cp -p '$C' /var/root/installation.plist.bak &&
launchctl stop com.apple.mobile.installd; sleep 1; cat '$C > "$DIR/inst.plist" &&
    python3 -I - "$DIR/inst.plist" <<'PY' &&
import plistlib, sys
p = sys.argv[1]
raw = open(p, "rb").read()
d = plistlib.loads(raw)
(d.get("System") or {}).pop("org.legacygram.app", None)
plistlib.dump(d, open(p, "wb"), fmt=plistlib.FMT_BINARY if raw[:6] == b"bplist" else plistlib.FMT_XML)
PY
    scp -q -O $OPTS $TGL_SSH_OPTS "$DIR/inst.plist" "$1:/var/tmp/inst.plist" &&
    ssh $OPTS $TGL_SSH_OPTS "$1" 'launchctl stop com.apple.mobile.installd; cat /var/tmp/inst.plist > '$C'; rm -f /var/tmp/inst.plist' ||
    { echo "preparation failed"; exit 1; }
fi
# installd runs as mobile and must be able to delete the package: it goes in a folder of mobile.
ssh $OPTS $TGL_SSH_OPTS "$1" 'cd /var/tmp && mv lg.ipa /var/mobile/Media/lg.ipa && chown mobile:mobile /var/mobile/Media/lg.ipa && chmod 755 lginstall &&
killall Legacygram 2>/dev/null; if ./lginstall /var/mobile/Media/lg.ipa; then echo "installed as a normal app"; R=0
else echo "INSTALLATION FAILED (details: /var/mobile/Library/Logs/MobileInstallation/mobile_installation.log.0)"; R=1
  if [ -d /var/root/Legacygram.app.old ] && ! ls -d /var/mobile/Applications/*/Legacygram.app >/dev/null 2>&1; then
    launchctl stop com.apple.mobile.installd; cat /var/root/installation.plist.bak > '$C'
    mv /var/root/Legacygram.app.old /Applications/Legacygram.app; su mobile -c uicache; echo "previous copy restored"; fi
fi
rm -f /var/mobile/Media/lg.ipa /var/tmp/lginstall; killall SpringBoard; sleep 10; exit $R'
"$HERE/phone_report.sh" "$1"
