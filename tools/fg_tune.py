"""Change the frame generation tuning live (/data/ps5-fg-tune.txt on the PS5).
Needs a tuning build (tune17 or later: the values found on 13.60 are its defaults). Changes apply within about a second, no relaunch.
Talks to the PS5 Web File Manager (port 8888); add --ftp to use an FTP server on 2121 instead.

usage:
  python3 fg_tune.py <ps5-ip> show
  python3 fg_tune.py <ps5-ip> off                 back to the built-in defaults (deletes the file)
  python3 fg_tune.py <ps5-ip> stock               the original v0.1 behaviour, for comparison
  python3 fg_tune.py <ps5-ip> ghost|hud|screen|edges|contact|blend|all|stock
  python3 fg_tune.py <ps5-ip> set key=value ...   change single values (others kept)
  options: --port N (web: 8888, ftp: 2121)   --ftp

keys (built-in default in brackets; v0.1 value after the slash where different):
  dilate        0..3   [1]    how far object motion spreads past its outline (2-3 = wider)
  occ_ratio     0.05.. [0.45] lower = stricter test for things touching the ground (tires, feet)
  occ_min       0..    [3.5]  lower = stricter, same test
  still_du      0..64  [4.5]  higher = more screen-still pixels (shadow under the car) kept still
  conflict_thr  0..255 [30/40] colour difference that counts as a double image ...
  conflict_mix  0..1   [1/0]  ... and how much to avoid it (0 = off)
  edge_thr      0.01.. [0.5]  depth step that counts as an outline ...
  edge_mix      0/1    [0]    ... 1 = show the real frame there (0 = off)
  occ_zwin      0..    [10/.05] how much farther the hidden thing may be for the contact test (higher = catches
                              the car showing up in the road below it)
  conflict_pick 0/1    [1/0]  on a double image: 0 = frame nearer in time, 1 = always the newer frame
  panel         0..2   [1/0]  minimap + status bars + money/stars kept real: 1 = no smearing of them into the
                              scene, 2 = also the icon row above the minimap
  border        0..400 [200/0] fade from the generated picture to the real frame over this many pixels where
                              the picture runs out at an edge (the bottom at speed; 4K pixels; 0 = off)
  compass       0/1    [1]    1 = compass bar shown from the real frame (sharp, game rate); 0 = interpolated
  hole          0..2   [2/0]  empty spots (nothing of the newer frame landed there): 1 = real frame where the
                              sample would come from outside the picture (bottom strip at speed); 2 = blend toward
                              the real frame by how empty the area is
  shade         0/1    [1/0]  1 = road uncovered behind the car keeps the real frames' brightness (car shadow)
  subs          0/1    [1/0]  1 = subtitle letters kept from the real frame (no ghost copies) - tune18b+
  soft          0/1    [1/0]  1 = the conflict pick fades in instead of flipping per pixel (speckle in shadows)
"""
import io, json, sys, urllib.error, urllib.parse, urllib.request

DIR, NAME = "/data", "ps5-fg-tune.txt"
PATH = DIR + "/" + NAME
PRESETS = {
    "hud": {"panel": "2"},
    "screen": {"border": "200"},
    "ghost": {"occ_zwin": "10", "conflict_thr": "30", "conflict_mix": "1", "conflict_pick": "1", "hole": "1"},
    "edges": {"dilate": "2", "edge_thr": "0.3", "edge_mix": "1"},
    "contact": {"occ_ratio": "0.25", "occ_min": "2", "still_du": "8"},
    "blend": {"conflict_thr": "30", "conflict_mix": "0.7"},
}
PRESETS["stock"] = {"dilate": "1", "occ_ratio": "0.45", "occ_min": "3.5", "still_du": "4.5", "conflict_thr": "40",
                    "conflict_mix": "0", "edge_thr": "0.5", "edge_mix": "0", "occ_zwin": "0.05", "conflict_pick": "0",
                    "panel": "0", "border": "0", "compass": "1", "hole": "0", "soft": "0", "shade": "0", "subs": "0"}
PRESETS["all"] = {**PRESETS["edges"], **PRESETS["contact"], **PRESETS["blend"], **PRESETS["ghost"],
                  **PRESETS["hud"], **PRESETS["screen"]}
KEYS = ["dilate", "occ_ratio", "occ_min", "still_du", "conflict_thr", "conflict_mix", "edge_thr", "edge_mix",
        "occ_zwin", "conflict_pick", "panel", "border", "compass", "hole", "soft", "shade", "subs"]

args = sys.argv[1:]
use_ftp = "--ftp" in args
if use_ftp:
    args.remove("--ftp")
port = 2121 if use_ftp else 8888
if "--port" in args:
    i = args.index("--port")
    port = int(args[i + 1])
    del args[i:i + 2]
if len(args) < 2:
    sys.exit(__doc__)
host, cmd = args[0], args[1]


class Web:
    def __init__(self):
        self.base = "http://%s:%d" % (host, port)

    def call(self, path, params, body=None, ctype=None, method="POST"):
        url = self.base + path + ("?" + urllib.parse.urlencode(params) if params else "")
        req = urllib.request.Request(url, data=body if body is not None else (b"" if method == "POST" else None),
                                     method=method)
        if ctype:
            req.add_header("Content-Type", ctype)
        try:
            with urllib.request.urlopen(req, timeout=20) as r:
                raw = r.read()
        except urllib.error.HTTPError as e:
            raw = e.read()
        try:
            return json.loads(raw.decode("utf-8", "replace"))
        except ValueError:
            return {"ok": False, "error": raw[:200].decode("utf-8", "replace")}

    def open_text(self):
        """GET /api/text: the file as plain text, its version in the X-Text-Version header; None if missing"""
        url = self.base + "/api/text?" + urllib.parse.urlencode({"path": PATH})
        try:
            with urllib.request.urlopen(urllib.request.Request(url, method="GET"), timeout=20) as r:
                return r.headers.get("X-Text-Version"), r.read().decode("utf-8", "replace")
        except urllib.error.HTTPError:
            return None

    def read(self):
        o = self.open_text()
        return o[1] if o else None

    def write(self, text):
        d = self.call("/api/text/create", {"path": DIR, "name": NAME})
        version = d.get("version") if d.get("ok") else None
        if version is None:
            o = self.open_text()
            version = o[0] if o else None
        if version is None:
            sys.exit("could not open %s through the web file manager: %s" % (PATH, d))
        s = self.call("/api/text/save", {"path": PATH, "version": version}, text.encode(),
                      "text/plain; charset=utf-8")
        if not s.get("ok"):
            sys.exit("save failed: %s" % s)

    def delete(self):
        self.call("/api/delete", None, urllib.parse.urlencode({"paths": PATH}).encode(),
                  "application/x-www-form-urlencoded")


class Ftp:
    def __init__(self):
        import ftplib
        self.ftplib = ftplib
        self.f = ftplib.FTP()
        self.f.connect(host, port, timeout=20)
        self.f.login()
        self.f.set_pasv(True)

    def read(self):
        buf = io.BytesIO()
        try:
            self.f.retrbinary("RETR " + PATH, buf.write)
        except self.ftplib.error_perm:
            return None
        return buf.getvalue().decode("utf-8", "replace")

    def write(self, text):
        self.f.storbinary("STOR " + PATH, io.BytesIO(text.encode()))

    def delete(self):
        try:
            self.f.delete(PATH)
        except self.ftplib.error_perm:
            pass


def parse(text):
    vals = {}
    for line in (text or "").splitlines():
        if "=" in line and not line.startswith("#"):
            k, v = line.split("=", 1)
            vals[k.strip()] = v.strip()
    return vals


def write(t, vals):
    text = "".join("%s=%s\n" % (k, vals[k]) for k in KEYS if k in vals)
    t.write(text)
    print("written:\n" + (text or "(empty = untuned)"))


try:
    t = Ftp() if use_ftp else Web()
    if cmd == "show":
        cur = parse(t.read())
        print("\n".join("%s=%s" % (k, cur[k]) for k in KEYS if k in cur) or "built-in defaults (no tuning file)")
    elif cmd == "off":
        t.delete()
        print("built-in defaults (no tuning file)")
    elif cmd in PRESETS:
        write(t, dict(PRESETS[cmd]))
    elif cmd == "set":
        cur = parse(t.read())
        for kv in args[2:]:
            k, _, v = kv.partition("=")
            if k not in KEYS or not v:
                sys.exit("unknown setting: %s (keys: %s)" % (kv, ", ".join(KEYS)))
            float(v)
            cur[k] = v
        write(t, cur)
    else:
        sys.exit(__doc__)
except OSError as e:
    sys.exit("cannot reach %s:%d (%s). Is the %s running, and does this Terminal session reach the PS5?"
             % (host, port, e, "FTP server" if use_ftp else "web file manager"))
