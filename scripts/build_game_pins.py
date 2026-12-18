"""Game pins: icons and names for the game's own blips.

Usage: python build_game_pins.py <viet-hoa text folder or texts dir with *.dtx>

Reads assets/data/mapgenie.json and assets/icons/mapgenie_atlas.png (or the release
atlas given with --atlas), writes:
  assets/data/game_pins.txt         <category id> <game text key hex>
  game-pins/scripts/leonida_pins.luau
  game-pins/scripts/leonida_pins/<n>.png   one icon per distinct atlas cell
"""
import json, pathlib, struct, sys, zlib, argparse

ROOT = pathlib.Path(__file__).resolve().parent.parent

LABEL_OVERRIDES = {
    "Big Bank": "Big Bank Jobs",
    "Low-End Jewelry Store": "Jewelry Store",
    "High-End Jewelry Store": "Jewelry Store",
    "Purchasable Garage": "Garage",
    "Rare Vehicle": "Collectible Vehicle",
    "Randy Vehicle": "Randy",
    "Moses Vehicle": "Moses",
    "Wyman's Untowables": "Wyman",
    "Unique Clothing": "Clothing",
    "Girly Pop": "Girlypop",
    "Unique Weapon Variant": "Unique Weapon Variant Kits",
    "Magazine, Book, or Comic": "Magazines, Books & Comics",
    "Yellow Box": "Collectible",
    "Vice City Club de Futbol": "Football",
    "B.A.M. Backyard Wrestling": "Backyard Wrestling",
    "Ed Universe": "ED Comics Universe",
    "Curiosity": "Curiosities",
    "Peewee Billboard": "Peewees Billboards",
    "NoFlusher Tag": "Collectible",
    "Mattress": "Mattresses",
    "Golf Course": "Golf",
    "Mini-Golf Course": "Mini Golf",
    "Pool Table": "Pool",
    "Meditation Spot": "Meditation",
    "Racing Introduction": "Racing",
    "Hamlet Boone Speedway": "Track Racing",
    "Bucket": "Buckets",
    "Chopper": "Motorcycles",
    "Topper": "Vehicles",
}


def read_dtx(path):
    b = path.read_bytes()
    if b[:8] != b"DTXT0002":
        return []
    out, pos = [], 24
    while pos + 12 <= len(b):
        h, ln_en, ln_vi = struct.unpack_from("<III", b, pos)
        end = pos + 12 + ln_en + ln_vi
        if ln_en > 20000 or ln_vi > 40000 or end > len(b):
            pos += 1
            continue
        try:
            en = b[pos + 12:pos + 12 + ln_en].decode("utf-8")
            b[pos + 12 + ln_en:end].decode("utf-8")
        except UnicodeDecodeError:
            pos += 1
            continue
        out.append((h, en.strip()))
        pos = end
    return out


def png_read_rgba(path):
    b = path.read_bytes()
    assert b[:8] == b"\x89PNG\r\n\x1a\n"
    pos, idat, w = 8, b"", 0
    while pos < len(b):
        ln, kind = struct.unpack_from(">I4s", b, pos)
        data = b[pos + 8:pos + 8 + ln]
        if kind == b"IHDR":
            w, h, depth, ctype, _, _, inter = struct.unpack(">IIBBBBB", data)
            assert depth == 8 and ctype == 6 and inter == 0, "atlas must be RGBA8, not interlaced"
        elif kind == b"IDAT":
            idat += data
        pos += 12 + ln
    raw = zlib.decompress(idat)
    stride = w * 4
    rows, prev = [], bytearray(stride)
    for y in range(h):
        f = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for x in range(stride):
            a = line[x - 4] if x >= 4 else 0
            up = prev[x]
            c = prev[x - 4] if x >= 4 else 0
            if f == 1:
                line[x] = (line[x] + a) & 255
            elif f == 2:
                line[x] = (line[x] + up) & 255
            elif f == 3:
                line[x] = (line[x] + ((a + up) >> 1)) & 255
            elif f == 4:
                p = a + up - c
                pa, pb, pc = abs(p - a), abs(p - up), abs(p - c)
                pr = a if pa <= pb and pa <= pc else (up if pb <= pc else c)
                line[x] = (line[x] + pr) & 255
        rows.append(bytes(line))
        prev = line
    return w, h, rows


def png_write_rgba(path, w, h, rows):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    raw = b"".join(b"\x00" + r for r in rows)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def halve(w, h, rows):
    """Half size, averaging 2x2 texels with premultiplied alpha: the game keeps few big sprites."""
    out = []
    for y in range(0, h - 1, 2):
        line = bytearray()
        for x in range(0, w - 1, 2):
            px = [rows[y + dy][(x + dx) * 4:(x + dx) * 4 + 4] for dy in (0, 1) for dx in (0, 1)]
            a = sum(p[3] for p in px)
            if a == 0:
                line += b"\0\0\0\0"
                continue
            line += bytes(round(sum(p[i] * p[3] for p in px) / a) for i in range(3)) + bytes([round(a / 4)])
        out.append(bytes(line))
    return w // 2, h // 2, out


def shown_categories(path):
    shown = set()
    if path and pathlib.Path(path).exists():
        for line in pathlib.Path(path).read_text(encoding="utf-8").splitlines():
            parts = line.split("\t")
            if len(parts) == 4 and parts[0] == "mapgenie" and parts[1] == "1":
                shown.add((parts[2], parts[3]))
    return shown


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("texts", help="folder with the game's text tables (*.dtx)")
    ap.add_argument("--atlas", default=str(ROOT / "assets" / "icons" / "mapgenie_atlas.png"))
    ap.add_argument("--filters", help="filters.txt whose shown categories get their icons first")
    a = ap.parse_args()
    shown = shown_categories(a.filters)

    texts = {}
    for p in sorted(pathlib.Path(a.texts).glob("*.dtx")):
        for h, en in read_dtx(p):
            texts.setdefault(en.lower(), h)

    data = json.loads((ROOT / "assets" / "data" / "mapgenie.json").read_text(encoding="utf-8"))
    w, h, rows = png_read_rgba(pathlib.Path(a.atlas))
    out_dir = ROOT / "game-pins" / "scripts" / "leonida_pins"
    out_dir.mkdir(parents=True, exist_ok=True)
    for old in out_dir.glob("*.png"):
        old.unlink()

    cells, labels, missing = {}, [], []
    ordered = [(g, c) for g in data["groups"] for c in g["categories"]]
    ordered.sort(key=lambda gc: (gc[0]["name"], gc[1]["name"]) not in shown)
    for g, c in ordered:
        name = c["name"]
        want = LABEL_OVERRIDES.get(name, name).lower()
        key = next((texts[x] for x in (want, want.rstrip("s"), want + "s") if x in texts), None)
        if key is None:
            missing.append(name)
        else:
            labels.append(f"{c['id']} {key:08X}")
        x, y, cw, ch = c["iconRect"]
        cell = cells.get((x, y, cw, ch))
        if cell is None:
            cell = len(cells) + 1
            cells[(x, y, cw, ch)] = cell
            crop = [rows[yy][x * 4:(x + cw) * 4] for yy in range(y, y + ch)]
            hw, hh, half = halve(cw, ch, crop)
            png_write_rgba(out_dir / f"{cell}.png", hw, hh, half)
        c["_cell"] = cell
    if missing:
        sys.exit("no game text for: " + ", ".join(missing))

    (ROOT / "assets" / "data" / "game_pins.txt").write_text(
        "# Game pins: <MapGenie category id> <game text key>, the name the game's card shows on the blip.\n"
        "# Made by scripts/build_game_pins.py from the game's own texts.\n" + "\n".join(labels) + "\n",
        encoding="utf-8", newline="\r\n")

    icons = "\n".join(f"    {{ {c['id']}, {c['_cell']} }}," for _, c in ordered)
    luau = LUAU.replace("@ICONS@", icons)
    (ROOT / "game-pins" / "scripts" / "leonida_pins.luau").write_text(luau, encoding="utf-8", newline="\n")
    print(f"{len(labels)} names, {len(cells)} icons")


LUAU = """--!strict
-- Leonida Map Tracker, game pins: the MapGenie icon of each category as a map sprite of the game.
-- Made by scripts/build_game_pins.py. The map mod reads the sprite hashes from vise.log.

local GameUI = require("game_ui")

local ICONS: { { number } } = {
@ICONS@
}

local cellSprite: { [number]: number } = {}
local nextIcon = 1
local ready = false
local full = false

vise.on_tick(function(_dt)
    if nextIcon > #ICONS then
        return
    end
    if not ready then
        GameUI.update()
        if not GameUI.capabilities.map_sprites then
            return
        end
        ready = true
        vise.log("LMT_PINS start " .. tostring(#ICONS))
    end
    for _ = 1, 8 do
        local entry = ICONS[nextIcon]
        if entry == nil then
            vise.log("LMT_PINS done")
            return
        end
        nextIcon += 1
        local cat, cell = entry[1], entry[2]
        local sprite = cellSprite[cell]
        if sprite == nil and full then
            continue
        end
        if sprite == nil then
            local made, err = GameUI.map.sprite("lmt_pin_" .. tostring(cell), { image = "leonida_pins/" .. tostring(cell) .. ".png", frame = "none" })
            if made == nil then
                vise.log("LMT_PINS fail " .. tostring(cell) .. " " .. tostring(err))
                full = err == "out_of_memory"
                continue
            end
            sprite = made
            cellSprite[cell] = made
        end
        vise.log(string.format("LMT_SPRITE %d %08X", cat, sprite :: number))
    end
end)
"""

if __name__ == "__main__":
    main()
