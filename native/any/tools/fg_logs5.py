"""Frame generation logs and resolve level, through the PS5 Web File Manager (port 8888).

usage:
  python3 fg_logs4.py <ps5-ip>              save the logs to ~/Downloads/fg-logs.txt (and print the key lines)
  python3 fg_logs4.py <ps5-ip> level        the level the last launch used (the highest = all fixes ... 0 = plainest)
  python3 fg_logs4.py <ps5-ip> level N      use level N from the next game launch
  python3 fg_logs4.py <ps5-ip> level auto   back to trying the highest level (steps down by itself after a crash)
"""
import json, os, sys, urllib.error, urllib.parse, urllib.request

args = sys.argv[1:]
port = 8888
if "--port" in args:
    i = args.index("--port")
    port = int(args[i + 1])
    del args[i:i + 2]
if not args:
    sys.exit(__doc__)
BASE = "http://%s:%d" % (args[0], port)
LEVEL = "/data/ps5-fg/switches/level"
LOGS = "/data/ps5-fg/logs/"  # V0.10 TEST 4+ keeps its logs here
FILES = [(LOGS + "ps5-worker.txt", 400), (LOGS + "ps5-fg-loader.txt", 60), (LOGS + "ps5-lsfg-run.txt", 60),
         (LOGS + "ps5-lsfg-stdout.txt", 80), (LOGS + "ps5-lsfg-dbg.txt", 40), (LOGS + "ps5-fg-auto.txt", 40),
         (LOGS + "ps5-lsfg-crash.txt", 60), (LOGS + "ps5-hang.txt", 60),
         (LOGS + "ps5-lsfg-err.txt", 40), (LOGS + "anyfg.txt", 60), (LOGS + "anyfg-prev.txt", 60), (LOGS + "ps5-fg-anyauto.txt", 30), (LOGS + "ps5-lsfg-heap.txt", 10),
         (LOGS + "ps5-chain.txt", 20), (LOGS + "ps5-lsfg-step.txt", 2), (LOGS + "ps5-lsfg-crash-raw.txt", 40),
         (LOGS + "ps5-fg-upscale.txt", 20), (LOGS + "ps5-lsfg-hdr.txt", 10)]


def get(path):
    url = BASE + "/api/text?" + urllib.parse.urlencode({"path": path})
    try:
        with urllib.request.urlopen(urllib.request.Request(url, method="GET"), timeout=30) as r:
            return r.headers.get("X-Text-Version"), r.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as e:
        return None, "(missing or unreadable: HTTP %d %s)" % (e.code, e.read()[:120].decode("utf-8", "replace"))
    except OSError as e:
        sys.exit("cannot reach the web file manager at %s: %s" % (BASE, e))


def post(path, params, body=b"", ctype=None):
    req = urllib.request.Request(BASE + path + "?" + urllib.parse.urlencode(params), data=body, method="POST")
    if ctype:
        req.add_header("Content-Type", ctype)
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            raw = r.read()
    except urllib.error.HTTPError as e:
        raw = e.read()
    except OSError as e:
        sys.exit("cannot reach the web file manager at %s: %s" % (BASE, e))
    try:
        return json.loads(raw.decode("utf-8", "replace"))
    except ValueError:
        return {"ok": False, "error": raw[:200].decode("utf-8", "replace")}


if len(args) >= 2 and args[1] == "level":
    if len(args) == 2:
        v, text = get(LOGS + "ps5-worker.txt")
        lines = [l for l in text.splitlines() if l.startswith("mvfg:") and "level" in l]
        print("\n".join(lines[-3:]) if lines else "no level line in the worker log yet")
    elif args[2] in ("auto", "0", "1", "2", "3", "4", "5"):
        post("/api/delete", {}, urllib.parse.urlencode({"paths": "/data/ps5-fg/switches/trying"}).encode(),
             "application/x-www-form-urlencoded")
    if len(args) == 2:
        pass
    elif args[2] == "auto":
        post("/api/delete", {}, urllib.parse.urlencode({"paths": LEVEL}).encode(), "application/x-www-form-urlencoded")
        print("level: auto (tries the highest at the next game launch)")
    elif args[2] in ("0", "1", "2", "3", "4", "5"):
        post("/api/delete", {}, urllib.parse.urlencode({"paths": LEVEL}).encode(), "application/x-www-form-urlencoded")
        d = post("/api/text/create", {"path": "/data", "name": "ps5-fg-level"})
        version = d.get("version") if d.get("ok") else get(LEVEL)[0]
        s = post("/api/text/save", {"path": LEVEL, "version": version}, (args[2] + "\n").encode(),
                 "text/plain; charset=utf-8")
        print("level %s from the next game launch" % args[2] if s.get("ok") else "save failed: %s" % s)
    else:
        sys.exit(__doc__)
    sys.exit(0)

out = []
for path, keep in FILES:
    v, text = get(path)
    lines = text.splitlines()
    out.append("===== %s (last %d of %d lines)" % (path, min(keep, len(lines)), len(lines)))
    out.extend(lines[-keep:])
report = "\n".join(out) + "\n"
dest = os.path.expanduser("~/Downloads/fg-logs.txt")
with open(dest, "w") as f:
    f.write(report)
for line in report.splitlines():
    if line.startswith("=====") or "mvfg:" in line or "compile" in line or "ACO" in line or "PSBC" in line \
            or "[dbg]" in line or line[:3] in ("c1 ", "c2 ", "c3 ", "c4 ", "c5 ", "c7 ", "w1 ", "w2 ", "w3 ", "w4 ",
                                               "u1 ", "u2 ", "u3 ", "d1 "):
        print(line)
print("\nsaved to", dest, "- attach that file")
