"""Game pins: the game's own names for the MapGenie categories, and the pin mode of each one.

Usage: python build_game_pins.py <viet-hoa text folder or texts dir with *.dtx>

Reads assets/data/mapgenie.json, writes:
  assets/data/game_pins.txt   <category id> <game text key hex>
  assets/data/pin_modes.txt   <category id> <mode>   0 services, 1 loot, 2 challenges
The mod cuts the icons from icons/mapgenie_atlas.png itself.
"""
import json, pathlib, struct, sys, argparse

ROOT = pathlib.Path(__file__).resolve().parent.parent

LABEL_OVERRIDES = {
    "Big Bank": "Big Bank Jobs",
    "Low-End Jewelry Store": "Jewelry Store",
    "High-End Jewelry Store": "Jewelry Store",
    "Purchasable Garage": "Garage",
    "Rare Vehicle": "Collectible Vehicle",
    "Key Valuable Vehicle": "Collectible Vehicle",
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


# One pin mode is shown at a time: 0 services (shops, services, activities), 1 loot (picked up once),
# 2 challenges (stunts, vehicles, photos). A group name takes all its categories, a category name wins.
LOOT_GROUPS = {"Exploration", "Kenton's Treasures", "Collectible Cards"}
LOOT_CATEGORIES = {"Watch", "Unique Clothing", "Jason's Magazine Style", "Lucia's Magazine Style", "Magazine Tattoo",
                   "Safe", "ATM (Towable)", "Kitty Litter Lab"}
CHALLENGE_GROUPS = {"Stunts", "Standout Vehicles", "WAiNK Locations", "AHOL Street Art - Geographies of Trash"}
CHALLENGE_CATEGORIES = {"Rare Vehicle", "Randy Vehicle", "Moses Vehicle", "Wyman's Untowables", "1010 Mural"}
# Markers and categories of each mode, checked against mapgenie.json
EXPECTED = {0: (1810, 63), 1: (1651, 37), 2: (901, 51)}


def pin_mode(group, category):
    if category in CHALLENGE_CATEGORIES:
        return 2
    if category in LOOT_CATEGORIES:
        return 1
    if group in CHALLENGE_GROUPS:
        return 2
    if group in LOOT_GROUPS:
        return 1
    return 0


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


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("texts", help="folder with the game's text tables (*.dtx)")
    a = ap.parse_args()

    texts = {}
    for p in sorted(pathlib.Path(a.texts).glob("*.dtx")):
        for h, en in read_dtx(p):
            texts.setdefault(en.lower(), h)

    data = json.loads((ROOT / "assets" / "data" / "mapgenie.json").read_text(encoding="utf-8"))
    markers = {}
    for m in data["markers"]:
        markers[m["catId"]] = markers.get(m["catId"], 0) + 1

    labels, modes, missing, counts = [], [], [], {}
    for g in data["groups"]:
        for c in g["categories"]:
            name = c["name"]
            want = LABEL_OVERRIDES.get(name, name).lower()
            key = next((texts[x] for x in (want, want.rstrip("s"), want + "s") if x in texts), None)
            if key is None:
                missing.append(name)
            else:
                labels.append(f"{c['id']} {key:08X}")
            mode = pin_mode(g["name"], name)
            modes.append(f"{c['id']} {mode}")
            pts, cats = counts.get(mode, (0, 0))
            counts[mode] = (pts + markers.get(c["id"], 0), cats + 1)
    if missing:
        sys.exit("no game text for: " + ", ".join(missing))
    if counts != EXPECTED:
        sys.exit(f"pin modes changed: {counts}, expected {EXPECTED}")

    (ROOT / "assets" / "data" / "game_pins.txt").write_text(
        "# Game pins: <MapGenie category id> <game text key>, the name the game's card shows on the blip.\n"
        "# Made by scripts/build_game_pins.py from the game's own texts.\n" + "\n".join(labels) + "\n",
        encoding="utf-8", newline="\r\n")
    (ROOT / "assets" / "data" / "pin_modes.txt").write_text(
        "# Game pins: <MapGenie category id> <mode>, one mode shown at a time: 0 services, 1 loot, 2 challenges.\n"
        "# Made by scripts/build_game_pins.py.\n" + "\n".join(modes) + "\n",
        encoding="utf-8", newline="\r\n")
    print(f"{len(labels)} names; modes (markers, categories): {counts}")


if __name__ == "__main__":
    main()
