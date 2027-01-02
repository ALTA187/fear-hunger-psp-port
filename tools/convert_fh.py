#!/usr/bin/env python3
"""Convert an RPG Maker MV project folder into the PSP package.

    python tools/convert_fh.py "<game>/www" "<package folder>" [data|img|audio ...]

The game folder is only read.  Without section names everything is converted.
Pictures and sounds may be plain (.png, .ogg) or encrypted (.rpgmvp, .rpgmvo).

Event lists are compiled to a small binary form (.evb): as parsed JSON the
common events alone need about 31 MB, compiled 1.8 MB.

.evb, little endian:
  header  "EVB1", nlists, ncmds, nwords, nevents, npages, ntiles, strbytes,
          nlights
  lists   nlists  x u32 first_cmd, u32 count
  cmds    ncmds   x u16 code, u8 indent, u8 nparams, u32 first_word
  words   nwords  x u32: value << 2 | tag (0 int, 1 string offset, 2 array:
                  word index of [count, items...])
  events  nevents x 5 i32
  pages   npages  x 20 i32
  tiles   ntiles  x i16 (padded to 4 bytes)
  lights  nlights x 4 i32: radius, 0xRRGGBB, switchable id, is fire (per event)
  strings NUL terminated UTF-8, offset 0 is ""
"""
import glob
import io
import json
import os
import re
import shutil
import struct
import sys
from concurrent.futures import ProcessPoolExecutor

from PIL import Image

PIC = 272 / 624                 # pictures, battle art: full screen height
DROP = {108, 408, 505}          # comments and the editor's copy of move routes


class Evb:
    def __init__(self):
        self.lists, self.cmds, self.words = [], [], []
        self.events, self.pages, self.tiles, self.lights = [], [], [], []
        self.strs, self.off, self.memo = [b"\0"], {"": 0}, {}
        self.size = 1

    def string(self, s):
        if s not in self.off:
            b = s.replace("\0", "").encode("utf-8") + b"\0"
            self.off[s] = self.size
            self.strs.append(b)
            self.size += len(b)
        return self.off[s]

    def value(self, v):
        if v is None:
            return 0
        if isinstance(v, (bool, int, float)):
            n = max(-(1 << 29), min((1 << 29) - 1, int(round(v))))
            return (n << 2) & 0xFFFFFFFF
        if isinstance(v, str):
            return self.string(v) << 2 | 1
        if isinstance(v, dict):
            if "list" in v:
                v = [v.get("repeat"), v.get("skippable"), v.get("wait"),
                     [[c["code"]] + (c.get("parameters") or [])
                      for c in v["list"] if c["code"]]]
            else:
                v = [v.get("name") or "", v.get("volume", 90),
                     v.get("pitch", 100), v.get("pan", 0)]
        return self.array([self.value(x) for x in v]) << 2 | 2

    def array(self, vals):
        i = len(self.words)
        self.words += [len(vals)] + vals
        return i

    def add_list(self, cmds):
        first = len(self.cmds)
        for c in cmds:
            if c["code"] in DROP:
                continue
            vals = [self.value(p) for p in c.get("parameters") or []]
            key = tuple(vals)
            if key not in self.memo:
                self.memo[key] = len(self.words)
                self.words += vals
            self.cmds.append((c["code"], c["indent"], len(vals), self.memo[key]))
        self.lists.append((first, len(self.cmds) - first))
        return len(self.lists) - 1

    def save(self, path):
        strs = b"".join(self.strs)
        strs += b"\0" * (-len(strs) % 4)
        tiles = self.tiles + [0] * (len(self.tiles) % 2)
        with open(path, "wb") as f:
            f.write(struct.pack("<4s8I", b"EVB1", len(self.lists),
                                len(self.cmds), len(self.words),
                                len(self.events), len(self.pages), len(tiles),
                                len(strs), len(self.lights)))
            for t in self.lists:
                f.write(struct.pack("<2I", *t))
            for t in self.cmds:
                f.write(struct.pack("<HBBI", *t))
            f.write(struct.pack("<%dI" % len(self.words), *self.words))
            for t in self.events:
                f.write(struct.pack("<5i", *t))
            for t in self.pages:
                f.write(struct.pack("<20i", *t))
            f.write(struct.pack("<%dh" % len(tiles), *tiles))
            for t in self.lights:
                f.write(struct.pack("<4i", *t))
            f.write(strs)


def load(game, name):
    with open(os.path.join(game, "data", name), encoding="utf-8-sig") as f:
        return json.load(f)


def dump(path, obj):
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(obj, f, ensure_ascii=False, separators=(",", ":"))


def map_page(b, p, note=""):
    c, im = p["conditions"], p["image"]
    route = 0
    if p["moveType"] == 3:
        route = b.value(p["moveRoute"]) >> 2
    flags = (p["walkAnime"] | p["stepAnime"] << 1 | p["directionFix"] << 2 |
             p["through"] << 3 |
             any(x["code"] == 108 and "<follower touch>" in x["parameters"][0]
                 for x in p["list"]) << 4 |
             bool(re.search("<no footsteps>", note, re.I)) << 5 |
             bool(re.search("<save event locations?>", note, re.I)) << 6)
    return (c["switch1Id"] if c["switch1Valid"] else 0,
            c["switch2Id"] if c["switch2Valid"] else 0,
            c["variableId"] if c["variableValid"] else 0, c["variableValue"],
            "ABCD".index(c["selfSwitchCh"]) + 1 if c["selfSwitchValid"] else 0,
            c["itemId"] if c["itemValid"] else 0,
            c["actorId"] if c["actorValid"] else 0,
            p["trigger"], p["priorityType"], p["moveType"], p["moveSpeed"],
            p["moveFrequency"], flags, b.string(im["characterName"]),
            im["characterIndex"], im["direction"], im["pattern"], im["tileId"],
            b.add_list(p["list"]), route)


LIGHT = re.compile(r"^\s*(Light|Fire)\s+(\d+)\s+#([0-9a-f]{6})(.*)", re.I)


def light(note):
    """TerraxLighting event note: Light|Fire radius #colour [Bn] [id]"""
    m = LIGHT.match(note or "")
    if not m:
        return (0, 0, 0, 0)
    ids = [int(w) for w in m.group(4).split() if w.isdigit()]
    return (int(m.group(2)), int(m.group(3), 16), ids[0] if ids else 0,
            int(m.group(1).lower() == "fire"))


def fogs(note):
    """VE_FogAndOverlay map notes -> [shown in battle, opacity, zoom %, ...].
    Every fog of the game is additive and uses the same picture.  The plugin
    reads "pan x" without a sign, so the notes' "-5" has no effect."""
    out = []
    for t in re.findall(r"<fog effect>(.*?)</fog effect>", note, re.S | re.I):
        name = re.search(r"name:\s*'([^']+)'", t).group(1)
        assert name.lstrip("$") == "Fog1" and re.search(r"blend:\s*1", t), t
        out[:1] = [int("$" in name)]
        out += [int(re.search(k + r":\s*(\d+)", t).group(1))
                for k in ("opacity", "zoom")]
    return out


def footsteps(game, tileset):
    """YEP_FootstepSounds: [name, volume, pitch] for terrain tags 0..7."""
    out = [["footstep_tile", 20, 70] for _ in range(8)]
    note = load(game, "Tilesets.json")[tileset]["note"]
    for tag, spec in re.findall(r"<terrain tag (\d+) footstep sound: *(.*?)>",
                                note, re.I):
        v = [s.strip() for s in spec.split(",")]
        out[int(tag)] = [v[0]] + [int(x) for x in v[1:]] + out[0][len(v):]
    return out


def convert_map(job):
    game, out, name = job
    m = load(game, name)
    b = Evb()
    b.words.append(0)                       # word 0: "no route"
    for e in m["events"]:
        if e:
            first = len(b.pages)
            for p in e["pages"]:
                b.pages.append(map_page(b, p, e["note"] + (
                    "<save event location>" if re.search("<save event locations?>",
                                                         m["note"], re.I) else "")))
            b.events.append((e["id"], e["x"], e["y"], len(e["pages"]), first))
            b.lights.append(light(e["note"]))
    b.tiles = m["data"]
    b.save(os.path.join(out, "data", name[:-5] + ".evb"))
    m["events"], m["data"] = [], []
    m["fog"] = fogs(m["note"])
    m["steps"] = footsteps(game, m["tilesetId"])
    dump(os.path.join(out, "data", name), m)
    return len(b.events)


BAGS = {"item": 0, "weapon": 1, "armor": 2}


def synthesis(r):
    """YEP_ItemSynthesis notes: recipes taught, ingredients needed."""
    note = r["note"]
    rec = [[BAGS[k.lower()], int(n)]
           for k, n in re.findall(r"<(item|weapon|armor) recipe: *(\d+)>", note, re.I)]
    m = re.search(r"<synthesis ingredients>(.*?)</synthesis ingredients>", note,
                  re.S | re.I)
    ing = [[BAGS[k.lower()], int(n), int(q or 1)] for k, n, q in
           re.findall(r"(item|weapon|armor) (\d+)(?:: *(\d+))?", m.group(1), re.I)
           ] if m else []
    assert len(rec) <= 8 and len(ing) <= 4, r["name"]
    if rec:
        r["rec"] = rec
    if ing:
        r["ing"] = ing


def data(game, out, pool):
    d = os.path.join(out, "data")
    os.makedirs(os.path.join(d, "troops"), exist_ok=True)
    skin_image(game, out)
    maps = sorted(f for f in os.listdir(os.path.join(game, "data"))
                  if re.match(r"Map\d+\.json$", f))
    counts = list(pool.map(convert_map, [(game, out, f) for f in maps]))
    print("maps: %d, most events %d" % (len(maps), max(counts)))

    ce = load(game, "CommonEvents.json")
    b = Evb()
    for i, c in enumerate(ce):
        n = b.add_list(c["list"] if c else [])
        b.events.append((i, c["trigger"] if c else 0,
                         c["switchId"] if c else 0, 0, n))
    b.save(os.path.join(d, "CommonEvents.evb"))

    n = 0
    for t in load(game, "Troops.json"):
        if not t:
            continue
        b = Evb()
        for m in t["members"]:
            b.events.append((m["enemyId"], m["x"], m["y"], int(m["hidden"]), 0))
        for p in t["pages"]:
            c = p["conditions"]
            row = [c["enemyValid"], c["enemyIndex"], c["enemyHp"],
                   c["actorValid"], c["actorId"], c["actorHp"],
                   c["switchValid"], c["switchId"], c["turnValid"],
                   c["turnA"], c["turnB"], c.get("turnEnding", False),
                   p["span"]]
            b.pages.append(tuple(int(v) for v in row) + (0,) * 5 +
                           (b.add_list(p["list"]), 0))
        b.save(os.path.join(d, "troops", "T%03d.evb" % t["id"]))
        n += 1
    print("common events: %d, troops: %d" % (len(ce) - 1, n))

    tdir = os.path.join(d, "tilesets")
    os.makedirs(tdir, exist_ok=True)
    for t in load(game, "Tilesets.json"):       # one small file per tileset
        if t:
            flags = (t["flags"] + [0] * 8192)[:8192]
            with open(os.path.join(tdir, "%d.flg" % t["id"]), "wb") as f:
                f.write(struct.pack("<8192i", *flags))
                for s in (t["tilesetNames"] + [""] * 9)[:9]:
                    f.write(s.encode("utf-8")[:79].ljust(80, b"\0"))
    for name in ("Actors", "Classes", "Skills", "Items", "Weapons", "Armors",
                 "Enemies", "States", "System"):
        rows = load(game, name + ".json")
        if isinstance(rows, list):
            for r in rows:
                if r and name not in ("Skills", "Items", "Weapons", "Armors",
                                      "Enemies", "States"):
                    r.pop("note", None)
        else:
            rows["switches"] = rows["variables"] = []
        if name == "Actors":            # initEquips drops what is not allowed
            classes, weapons, armors = (load(game, n + ".json") for n in
                                        ("Classes", "Weapons", "Armors"))
            for r in rows:
                if not r:
                    continue
                have = {(q["code"], q["dataId"]) for q in
                        r["traits"] + classes[r["classId"]]["traits"]}
                for s, e in enumerate(r["equips"][:5]):
                    q = (armors if s else weapons)[e] if e else None
                    if q and (q["etypeId"] != s + 1 or
                              ((52, q["atypeId"]) if s else (51, q["wtypeId"])) not in have):
                        r["equips"][s] = 0
        if name == "Skills":            # YEP_BattleEngineCore sequences
            anims = load(game, "Animations.json")
            for r in rows:
                m = r and re.search("<target action>(.*?)</target action>", r["note"],
                                    re.S | re.I)
                if m:                   # the sequence replaces "repeats"
                    r["hits"] = len(re.findall("action effect", m.group(1), re.I))
                    an = anims[r["animationId"]] if r["animationId"] > 0 else None
                    if an and (an["position"] == 3 or r["scope"] in (2, 8, 10)):
                        r["hits"] += max(1, r["repeats"])   # isWholeAction
                    r["repeats"] = 1
        if name in ("Items", "Weapons", "Armors"):
            for r in rows:
                if r:
                    synthesis(r)
        dump(os.path.join(d, name + ".json"), rows)


# --- images ---------------------------------------------------------------

def shrink(im, w, h):
    """BOX on premultiplied pixels: no colour halo, and 3 px -> 2 px never
    mixes neighbouring 24 px autotile quarters."""
    w, h = max(1, w), max(1, h)
    return im.convert("RGBA").convert("RGBa").resize((w, h), Image.BOX).convert("RGBA")


def grid(im, cols, rows, scale):
    """Shrink a sheet frame by frame so that every frame stays on whole pixels."""
    fw, fh = im.width // cols, im.height // rows
    w, h = max(1, round(fw * scale)), max(1, round(fh * scale))
    im = im.crop((0, 0, fw * cols, fh * rows))
    if w * 3 == fw * 2 and h * 3 == fh * 2:
        return shrink(im, w * cols, h * rows)
    out = Image.new("RGBA", (w * cols, h * rows))
    for r in range(rows):
        for c in range(cols):
            cell = im.crop((c * fw, r * fh, (c + 1) * fw, (r + 1) * fh))
            out.paste(shrink(cell, w, h), (c * w, r * h))
    return out


# --- encrypted copies -----------------------------------------------------
# RPG Maker MV puts a 16-byte header before the file and XORs the file's first
# 16 bytes with System.json's encryptionKey (Decrypter in rpg_core.js).

KEY = b""


def set_key(key):
    global KEY
    KEY = key


def find_key(game):
    text = load(game, "System.json").get("encryptionKey") or ""
    return bytes.fromhex(text) if re.fullmatch("[0-9a-fA-F]{32}", text) else b""


def read_asset(path):
    """The bytes of a picture or sound as a plain PNG or OGG file"""
    with open(path, "rb") as f:
        b = f.read()
    if not b.startswith(b"RPGMV\0"):
        return b
    if not KEY:
        raise ValueError("encrypted, but System.json has no usable encryptionKey")
    return bytes(x ^ y for x, y in zip(b[16:32], KEY)) + b[32:]


def base_name(path):
    return os.path.splitext(os.path.basename(path))[0]


def assets(game, folder, plain, encrypted):
    """The files of one kind; a plain file wins over its encrypted twin"""
    found = {}
    for ext in (encrypted, plain):
        for f in glob.glob(os.path.join(glob.escape(game), *folder, "*" + ext)):
            if not os.path.basename(f).startswith("._"):
                found[base_name(f).lower()] = f
    return [found[k] for k in sorted(found)]


def picture(game, folder, name):
    path = os.path.join(game, "img", folder, name + ".png")
    other = path[:-4] + ".rpgmvp"
    return other if os.path.exists(other) and not os.path.exists(path) else path


def check_key(game):
    """Stop early when the key does not open this copy's files.  Window.png
    says nothing: RPG Maker MV always leaves it plain.  Some copies hold WebP
    pictures (RIFF) under a .png name."""
    for folder, plain, enc, magic in (
            (("img", "characters"), ".png", ".rpgmvp", (b"\x89PNG", b"RIFF")),
            (("audio", "se"), ".ogg", ".rpgmvo", b"OggS")):
        files = [f for f in assets(game, folder, plain, enc) if os.path.getsize(f) > 32]
        if not files:
            raise ValueError("no %s or %s files in %s" % (plain, enc, os.path.join(*folder)))
        if not read_asset(files[0]).startswith(magic):
            raise ValueError("the encryptionKey does not open " + files[0])


def save(im, path):
    """path.fhi: a picture that the PSP loads quickly (engine/src/image.c).
    "FHI1", u16 width, height, rows per block, 0, then the blocks: u32 colour
    bytes, u32 alpha bytes (0 = opaque), TGA packets of both"""
    w, h = im.size
    rows = max(1, 16384 // w)
    rgb, alpha = im.convert("RGB"), im.getchannel("A")
    b = bytearray(b"FHI1" + struct.pack("<4H", w, h, rows, 0))
    for y in range(0, h, rows):
        box = (0, y, w, min(h, y + rows))
        a = alpha.crop(box)
        c = rgb.crop(box).tobytes("tga_rle", "RGB", 1)
        a = b"" if a.getextrema() == (255, 255) else a.tobytes("tga_rle", "L", 1)
        b += struct.pack("<2I", len(c), len(a)) + c + a
    with open(path + ".fhi", "wb") as f:
        f.write(b)
    if os.path.exists(path + ".png"):           # from an older converter
        os.remove(path + ".png")


def image_job(job):
    kind, src, out = job
    base = base_name(src)
    try:
        im = Image.open(io.BytesIO(read_asset(src))).convert("RGBA")
    except Exception as e:                      # 0-byte or broken leftovers
        return "skip %s: %s" % (src, e)
    d = os.path.join(out, "img", kind)
    if kind == "tilesets":
        save(shrink(im, im.width * 2 // 3, im.height * 2 // 3), os.path.join(d, base))
    elif kind == "characters":
        if "$" in base[:len(base) - len(base.lstrip("!$"))]:
            save(grid(im, 3, 4, 2 / 3), os.path.join(d, base))
        else:
            im = grid(im, 12, 8, 2 / 3)
            w, h = im.width // 4, im.height // 2
            for i in range(8):
                x, y = i % 4 * w, i // 4 * h
                cell = im.crop((x, y, x + w, y + h))
                if cell.getchannel("A").getbbox():
                    save(cell, os.path.join(out, "img", "chars", "%s_%d" % (base, i)))
    elif kind == "faces":
        w, h = im.width // 4, im.height // 2
        for i in range(8):
            x, y = i % 4 * w, i // 4 * h
            cell = im.crop((x, y, x + w, y + h))
            if cell.getchannel("A").getbbox():
                save(shrink(cell, 54, 54), os.path.join(out, "img", "faces_fit", "%s_%d" % (base, i)))
    elif kind == "sv_actors":
        save(grid(im, 9, 6, PIC), os.path.join(d, base))
    elif kind in ("titles1", "titles2", "battlebacks1", "battlebacks2"):
        save(shrink(im, 480, 272), os.path.join(d, base))
    elif kind == "parallaxes":
        save(shrink(im, im.width * 2 // 3, im.height * 2 // 3), os.path.join(d, base))
    elif kind == "system":
        if base == "Balloon":
            im = shrink(im, im.width * 2 // 3, im.height * 2 // 3)
            for r in range(min(15, im.height // 32)):
                save(im.crop((0, r * 32, 256, r * 32 + 32)), os.path.join(d, "balloon_%d" % (r + 1)))
        else:
            save(im, os.path.join(d, base))
    else:                                       # pictures, enemies
        save(shrink(im, round(im.width * PIC), round(im.height * PIC)), os.path.join(d, base))
    return ""


def skin_image(game, out):
    """img/system/skin.png: Window.png's frame (42x42) and cursor (21x21)"""
    im = Image.open(io.BytesIO(read_asset(picture(game, "system", "Window")))).convert("RGBA")
    frame = im.crop((96, 0, 192, 96))
    frame.paste((0, 0, 0, 0), (24, 24, 72, 72))         # the scroll arrows
    o = Image.new("RGBA", (64, 42))
    o.paste(shrink(frame, 42, 42), (0, 0))
    o.paste(shrink(im.crop((96, 96, 144, 144)), 21, 21), (42, 0))
    os.makedirs(os.path.join(out, "img", "system"), exist_ok=True)
    save(o, os.path.join(out, "img", "system", "skin"))


def fog_image(game, out):
    """data/fog.raw: the fog picture, 256x256 grey"""
    im = Image.open(io.BytesIO(read_asset(picture(game, "fogs", "Fog1")))).convert("L")
    with open(os.path.join(out, "data", "fog.raw"), "wb") as f:
        f.write(im.resize((256, 256), Image.BOX).tobytes())


KINDS = ("tilesets", "characters", "faces", "sv_actors", "titles1", "titles2",
         "battlebacks1", "battlebacks2", "parallaxes", "pictures", "enemies",
         "system")


def images(game, out, pool):
    jobs = []
    for k in KINDS + ("chars", "faces_fit"):
        os.makedirs(os.path.join(out, "img", k), exist_ok=True)
    for k in KINDS:
        for f in assets(game, ("img", k), ".png", ".rpgmvp"):
            jobs.append((k, f, out))
    # Largest first, so that no worker is left with a big sheet at the end.
    jobs.sort(key=lambda j: -os.path.getsize(j[1]))
    for msg in pool.map(image_job, jobs, chunksize=4):
        if msg:
            print(msg)
    print("images: %d sheets" % len(jobs))


def audio(game, out, pool):
    n = 0
    for k in ("bgm", "bgs", "me", "se"):
        d = os.path.join(out, "audio", k)
        os.makedirs(d, exist_ok=True)
        for f in assets(game, ("audio", k), ".ogg", ".rpgmvo"):
            with open(os.path.join(d, base_name(f) + ".ogg"), "wb") as o:
                o.write(read_asset(f))
            n += 1
    d = os.path.join(out, "fonts")
    os.makedirs(d, exist_ok=True)
    shutil.copyfile(os.path.join(game, "fonts", "Eczar-Regular.ttf"),
                    os.path.join(d, "gamefont.ttf"))
    print("audio: %d files" % n)


# --- battle database ------------------------------------------------------
# data/battle.bin (little endian, see engine/src/fhbattle.c):
#   "FHB1", then for actor, class, weapon, armor, state, enemy: u32 count
#   per kind and row: i32 first trait, i32 trait count
#   states   12 i32: restriction, auto removal, min, max turns, by damage,
#            chance, at battle end, by restriction, motion, icon, flags, priority
#   enemies  32 i32: 8 params, name, battler, action count, pad, 4 x (skill,
#            rating, condition type, param1 x1000, param2 x1000)
#   weapons  2 i32: attack skill, critical bonus %
#   u32 trait count, traits: i16 code, i16 data, f32 value;  strings

def battle_db(game, out):
    kinds = ["Actors", "Classes", "Weapons", "Armors", "States", "Enemies"]
    rows = [load(game, k + ".json") for k in kinds]
    strs = bytearray(b"\0")

    def string(t):
        at = len(strs)
        strs.extend(t.encode("utf-8") + b"\0")
        return at
    traits, index = bytearray(), bytearray()
    n = 0
    for r in rows:
        for x in r:
            t = x["traits"] if x else []
            index.extend(struct.pack("<2i", n, len(t)))
            for y in t:
                traits.extend(struct.pack("<2hf", y["code"], y["dataId"], y["value"]))
            n += len(t)
    body = bytearray()
    for x in rows[4]:
        if not x:
            body.extend(bytes(48))
            continue
        flags = (("return b.hp - 1" in x["note"]) | ("Taunt>" in x["note"]) << 1 |
                 ("forcedCriticalHit" in x["note"] or "ForcedCriticalHit" in x["note"]) << 2)
        body.extend(struct.pack("<12i", x["restriction"], x["autoRemovalTiming"],
                                x["minTurns"], x["maxTurns"], x["removeByDamage"],
                                x["chanceByDamage"], x["removeAtBattleEnd"],
                                x["removeByRestriction"], x["motion"], x["iconIndex"],
                                flags, x["priority"]))
    for x in rows[5]:
        if not x:
            body.extend(bytes(128))
            continue
        a = [v for y in x["actions"][:4] for v in (
            y["skillId"], y["rating"], y["conditionType"],
            int(y["conditionParam1"] * 1000), int(y["conditionParam2"] * 1000))]
        body.extend(struct.pack("<32i", *x["params"], string(x["name"]),
                                string(x["battlerName"]), len(x["actions"][:4]), 0,
                                *(a + [0] * (20 - len(a)))))
    for x in rows[2]:
        note = x["note"] if x else ""
        sk = re.search(r"<skill_id:\s*(\d+)", note)
        cr = re.search(r"<Critical Multiplier:\s*([+-]?\d+)", note)
        body.extend(struct.pack("<2i", int(sk.group(1)) if sk else 0,
                                int(cr.group(1)) if cr else 0))
    with open(os.path.join(out, "data", "battle.bin"), "wb") as f:
        f.write(b"FHB1" + struct.pack("<6I", *map(len, rows)) + index + body +
                struct.pack("<I", n) + traits + strs)
    print("battle: %d traits" % n)


# --- animations -----------------------------------------------------------
# data/anim.bin: "ANM1", u32 count, u32 frames, u32 cells, u32 timings
#   count   x 8 i32: position, frames, first frame, timings, first timing,
#                    sheet 1, sheet 2 (string offsets), 0
#   frames  x 2 i32: first cell, cells
#   cells   x 8 i16: pattern, x, y, scale, rotation, mirror, opacity, blend
#   timings x 10 i32: frame, scope, r, g, b, a, duration, volume, pitch, se
#   strings
# img/anim_cells/<sheet>_<n>.png: the 192 px cells that are used, at 96x96

def anim_job(job):
    src, out, cells = job
    base = base_name(src)
    try:
        im = Image.open(io.BytesIO(read_asset(src))).convert("RGBA")
    except Exception as e:
        return "skip %s: %s" % (src, e)
    for c in cells:
        x, y = c % 5 * 192, c // 5 * 192
        if y + 192 > im.height + 191:
            continue
        save(shrink(im.crop((x, y, x + 192, y + 192)), 96, 96), os.path.join(out, "img", "anim_cells", "%s_%d" % (base, c)))
    return ""


def anims(game, out, pool):
    rows, frames, cells, timings = bytearray(), bytearray(), bytearray(), bytearray()
    strs, seen, used = bytearray(b"\0"), {"": 0}, {}

    def string(t):
        if t not in seen:
            seen[t] = len(strs)
            strs.extend(t.encode("utf-8") + b"\0")
        return seen[t]
    data = load(game, "Animations.json")
    nf = nc = nt = 0
    for a in data:
        if not a:
            rows.extend(bytes(32))
            continue
        sheets = (a["animation1Name"], a["animation2Name"])
        rows.extend(struct.pack("<8i", a["position"], len(a["frames"]), nf,
                                len(a["timings"]), nt, string(sheets[0]),
                                string(sheets[1]), 0))
        for fr in a["frames"]:
            cs = [c for c in fr if c and c[0] >= 0 and sheets[c[0] >= 100]]
            frames.extend(struct.pack("<2i", nc, len(cs)))
            for c in cs:
                cells.extend(struct.pack("<8h", *(int(v or 0) for v in c[:8])))
                used.setdefault(sheets[c[0] >= 100], set()).add(c[0] % 100)
            nc += len(cs)
            nf += 1
        for t in a["timings"]:
            se = t["se"] or {"name": "", "volume": 0, "pitch": 100}
            timings.extend(struct.pack("<10i", t["frame"], t["flashScope"],
                                       *map(int, t["flashColor"]), t["flashDuration"],
                                       se["volume"], se["pitch"], string(se["name"])))
            nt += 1
    with open(os.path.join(out, "data", "anim.bin"), "wb") as f:
        f.write(b"ANM1" + struct.pack("<4I", len(data), nf, nc, nt) + rows +
                frames + cells + timings + strs)
    os.makedirs(os.path.join(out, "img", "anim_cells"), exist_ok=True)
    jobs = [(picture(game, "animations", k), out, sorted(v))
            for k, v in used.items()]
    for msg in pool.map(anim_job, jobs):
        if msg:
            print(msg)
    print("animations: %d, %d cells" % (len(data) - 1, sum(map(len, used.values()))))


def pack(out):
    """img/<folder>/*.fhi -> img/<folder>.pak (engine/src/image.c), so that
    the PSP does not search the card for every picture"""
    for d in sorted(glob.glob(os.path.join(glob.escape(out), "img", "*"))):
        files = glob.glob(os.path.join(glob.escape(d), "*.fhi"))
        if not files:
            continue
        files.sort(key=lambda f: base_name(f).encode("utf-8").lower())
        names, rows, at = bytearray(), [], 0
        for f in files:
            size = os.path.getsize(f)
            rows.append((len(names), at, size))
            names += base_name(f).encode("utf-8") + b"\0"
            at += size
        start = 12 + 12 * len(rows) + len(names)
        with open(d + ".tmp", "wb") as o:
            o.write(b"FPK1" + struct.pack("<2I", len(rows), len(names)))
            for name, at, size in rows:
                o.write(struct.pack("<3I", name, start + at, size))
            o.write(names)
            for f in files:
                with open(f, "rb") as i:
                    o.write(i.read())
        os.replace(d + ".tmp", d + ".pak")
        for f in files:
            os.remove(f)
    print("packed")


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    game, out, what = sys.argv[1], sys.argv[2], sys.argv[3:]
    steps = {"data": data, "battle": lambda g, o, p: battle_db(g, o),
             "fog": lambda g, o, p: fog_image(g, o),
             "img": images, "anim": anims, "audio": audio}
    set_key(find_key(game))
    try:
        check_key(game)
    except (OSError, ValueError) as e:
        print("Cannot read this copy: %s" % e)
        return 1
    with ProcessPoolExecutor(6, initializer=set_key, initargs=(KEY,)) as pool:
        for name in what or steps:
            steps[name](game, out, pool)
    pack(out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
