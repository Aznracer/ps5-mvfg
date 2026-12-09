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


# the manager's text check cannot tell whether an extension-less file exists ("text_type_not_editable" either way), so
# the answers of create and delete are what is reported; the loader's log (anyfg.txt) lists a game's switches at its
# launch: "<title ID>: its switches now: ..."
if args[1] == "on":
    code, d = call("/api/text/create", {"path": DIR, "name": args[2]})
    if code == 200 and d.get("ok", True):
        if d.get("version"):
            call("/api/text/save", {"path": PATH, "version": d["version"]}, b"on\n", "text/plain; charset=utf-8")
        print("%s: ON (created)" % args[2])
    elif "exist" in json.dumps(d).lower():
        print("%s: ON (it was there already)" % args[2])
    else:
        print("%s: create failed - the file manager said %s %s" % (args[2], code, d))
elif args[1] == "off":
    code, d = call("/api/delete", None, urllib.parse.urlencode({"paths": PATH}).encode(), "application/x-www-form-urlencoded")
    if not d.get("ok", False):
        print("%s: delete failed - the file manager said %s %s" % (args[2], code, d))
    else:
        for _ in range(25):  # a delete runs in the background: confirmed once the manager says "not found"
            if not is_set():
                print("%s: off" % args[2])
                break
            time.sleep(0.2)
        else:
            print("%s: off (delete accepted; the file manager cannot confirm a name without an extension)" % args[2])
else:
    state = is_set()
    if state and ODD and "not_editable" in ODD:
        print("%s: cannot tell (the file manager answers the same for a name without an extension that is there and "
              "one that is not); the next launch's anyfg.txt lists the game's switches" % args[2])
    else:
        print("%s: %s" % (args[2], "ON" if state else "off"))
