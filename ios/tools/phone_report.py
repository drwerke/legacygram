# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Second half of phone_report.sh: reads the tar stream from stdin, in memory, and prints only the facts listed there."""
import datetime
import io
import plistlib
import re
import sys
import tarfile

APP = "org.legacygram.app"
data = sys.stdin.buffer.read()
if not data:
    sys.exit("no data received from the phone (wrong password, phone unreachable or 'tar' missing)")
files = {}
with tarfile.open(fileobj=io.BytesIO(data), mode="r|") as t:
    for m in t:
        if m.isfile() and m.size < 8 << 20:
            files[m.name] = (m.mtime, t.extractfile(m).read())


def plist(b):
    try:
        return plistlib.loads(b)
    except Exception:
        return None


def mentions(o):
    """Count of strings equal to the app's bundle id anywhere in a plist."""
    if isinstance(o, dict):
        return sum(mentions(k) + mentions(v) for k, v in o.items())
    if isinstance(o, list):
        return sum(mentions(v) for v in o)
    return int(o == APP)


def find_section(o):
    if isinstance(o, dict):
        if APP in o:
            return o[APP]
        for v in o.values():
            r = find_section(v)
            if r is not None:
                return r
    return None


def when(ts):
    return datetime.datetime.fromtimestamp(ts).strftime("%d/%m %H:%M:%S")


print("=== LEGACYGRAM: REPORT FROM THE PHONE ===")
print("PC time:", when(datetime.datetime.now().timestamp()))
for n, (mt, b) in files.items():
    if n.endswith("SystemVersion.plist"):
        print("iOS:", (plist(b) or {}).get("ProductVersion"))
    if n.endswith("Legacygram.app/Info.plist"):
        p = plist(b) or {}
        print("app:", p.get("CFBundleShortVersionString"), "background:", p.get("UIBackgroundModes"), "copied:", when(mt))

print("--- diagnostics")
pref = next((b for n, (mt, b) in files.items() if n.endswith("Preferences/%s.plist" % APP)), None)
p = plist(pref) if pref else None
diag = (p or {}).get("org.legacygram.diagnostics")
if p is None:
    print("app preferences: missing or unreadable")
elif not diag:
    print("no counter saved")
else:
    for k in sorted(k for k in diag if k[:2] in ("n.", "v.")):
        t = diag.get("t." + k[2:])
        print("%-18s %-12s %s" % (k, round(diag[k], 1), when(t) if t else ""))

print("--- does iOS know the app as a notification source?")
bb = [(n, plist(b)) for n, (mt, b) in files.items() if "/BulletinBoard/" in n]
if not bb:
    print("no BulletinBoard file found")
for n, o in bb:
    print(n.rsplit("/", 1)[1], ": lines mentioning Legacygram =", mentions(o))
    s = find_section(o)
    if isinstance(s, bytes):
        a = plist(s)
        if isinstance(a, dict) and "$objects" in a:
            root = next((x for x in a["$objects"] if isinstance(x, dict) and "$class" in x), {})
            s = {k: v for k, v in root.items() if isinstance(v, (int, bool))}
        else:
            s = "archivio di %d byte" % len(s)
    if isinstance(s, dict):
        s = {k: v for k, v in s.items() if isinstance(v, (int, bool))}
    if s is not None:
        print("   settings:", s)

print("--- copy of the app data kept by iOS (uicache)")
for n, (mt, b) in files.items():
    if n.endswith("com.apple.mobile.installation.plist"):
        o = plist(b) or {}
        for kind in ("System", "User"):
            e = (o.get(kind) or {}).get(APP) if isinstance(o.get(kind), dict) else None
            if isinstance(e, dict):
                print("list %s: version %s, SBAppUsesLocalNotifications=%s, background=%s, path=%s, type=%s, updated %s" % (
                    kind, e.get("CFBundleShortVersionString"), e.get("SBAppUsesLocalNotifications"), e.get("UIBackgroundModes"),
                    e.get("Path"), e.get("ApplicationType"), when(mt)))
            else:
                print("list %s: Legacygram absent" % kind)
    if n.endswith("com.apple.springboard.plist"):
        print("SpringBoard preferences, lines mentioning Legacygram =", mentions(plist(b) or {}))
print("old TGL6 app present:", any(n.endswith("TGL6.app/Info.plist") for n in files))

print("--- Legacygram crashes")
logs = sorted(((mt, n, b) for n, (mt, b) in files.items() if "CrashReporter" in n and "egacygram" in n), reverse=True)
print("found:", len(logs))
keep = re.compile(r"^(Date/Time|Exception|Termination|Triggered|Highlighted|Elapsed|Application Specific|Crashed|Last Exception|OS Version|Hardware)")
for mt, n, b in logs[:3]:
    txt = b.decode("utf-8", "replace")
    pl = plist(b)
    if isinstance(pl, dict):
        txt = str(pl.get("description", ""))
    lines = txt.splitlines()
    print("*", when(mt), n.rsplit("/", 1)[1])
    for i, l in enumerate(lines):
        if keep.match(l):
            print("  ", l[:160])
        if re.match(r"^(Thread \d+.*Crashed|Last Exception Backtrace)", l):
            for x in lines[i:i + 16]:
                print("     ", x[:130])
low = [(mt, b) for n, (mt, b) in files.items() if "LowMemory" in n and b"Legacygram" in b]
print("low-memory events that mention Legacygram:", len(low), "ultimo:", when(max(m for m, _ in low)) if low else "-")
print("=== END ===")
