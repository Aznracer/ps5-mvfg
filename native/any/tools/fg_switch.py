"""Turn one /data/ps5-fg/switches/<name> switch on or off, through the PS5 Web File Manager (port 8888).

usage:
  python3 fg_switch.py <ps5-ip> on <name>     create the switch
  python3 fg_switch.py <ps5-ip> off <name>    delete it
  python3 fg_switch.py <ps5-ip> show <name>   whether it is set
"""
import json, sys, time, urllib.error, urllib.parse, urllib.request

args = [a for a in sys.argv[1:]]
if len(args) != 3 or args[1] not in ("on", "off", "show"):
    sys.exit(__doc__)
BASE = "http://%s:8888" % args[0]
DIR = "/data/ps5-fg/switches"
PATH = DIR + "/" + args[2]


def call(path, params, body=b"", ctype=None, method="POST"):
    url = BASE + path + ("?" + urllib.parse.urlencode(params) if params else "")
    req = urllib.request.Request(url, data=body if method == "POST" else None, method=method)
    if ctype:
        req.add_header("Content-Type", ctype)
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            raw = r.read()
            code = r.status
    except urllib.error.HTTPError as e:
        raw, code = e.read(), e.code
    except OSError as e:
        sys.exit("cannot reach the web file manager at %s: %s" % (BASE, e))
    try:
        return code, json.loads(raw.decode("utf-8", "replace"))
    except ValueError:
        return code, {"raw": raw[:200].decode("utf-8", "replace")}


def is_set():
    """a switch is a file or a folder (the in-game menu makes folders): set unless the manager says it is not found"""
    code, d = call("/api/text", {"path": PATH}, method="GET")
    if code == 200:
        return True
    ec = d.get("error_code")
    if ec in ("file_not_found", "not_found", "no_such_file"):
        return False
    global ODD
    ODD = "%s %s" % (code, ec or d)  # a folder, or something this script does not know: said, not guessed
    return True


ODD = None


if args[1] == "on":
    # always asked to create: the manager's text check cannot tell an extension-less file that exists from one that
    # does not (it answered "text_type_not_editable" for a switch the game never saw); "exists" is fine
    if True:
        code, d = call("/api/text/create", {"path": DIR, "name": args[2]})
        print("the file manager answered: %s %s" % (code, d))
        if code != 200 or not d.get("ok", True):
            print("create failed: %s" % d)
        elif d.get("version"):
            call("/api/text/save", {"path": PATH, "version": d["version"]}, b"on\n", "text/plain; charset=utf-8")
elif args[1] == "off":
    code, d = call("/api/delete", None, urllib.parse.urlencode({"paths": PATH}).encode(), "application/x-www-form-urlencoded")
    if not d.get("ok", False):
        print("delete failed: %s" % d)
# the manager works in the background (a delete answers with a task id): wait up to 5 s for the change to show
want = {"on": True, "off": False}.get(args[1])
for _ in range(25):
    if want is None or is_set() == want:
        break
    time.sleep(0.2)
state = is_set()
print("%s: %s%s" % (args[2], "ON" if state else "off", " (the file manager said: %s)" % ODD if state and ODD else ""))
