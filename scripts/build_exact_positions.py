"""Build data/exact_positions.txt from jeanropke's GTAVIMap data."""

import argparse
from collections import Counter
import json
import math
import sys
from pathlib import Path
from urllib.request import urlopen

sys.path.insert(0, str(Path(__file__).resolve().parent))  # also with python -I
from game_item_rules import card_variant, CARD_ALIASES, load_item_table, norm  # noqa: E402

BASE_URL = "https://jeanropke.github.io/GTAVIMap/data/gtavi/"
MAX_DISTANCE = 20
CLUSTER_RADIUS = 5

LAYERS = {
    "Meteorite": ("catalog-locations", "native_meteorites"),
    "Cocaine Flamingo": ("cocaine-flamingos", "native_cocaine_flamingos"),
    "Safe": ("safes-vehicles", "native_keypad_safes"),
    "Jason's Magazine Style": ("style-magazines", "native_style_magazines"),
    "Lucia's Magazine Style": ("style-magazines", "native_style_magazines"),
    "Magazine Tattoo": ("magazine-collections", "native_tattoo_magazines"),
    "Watch": ("luxury-watches", "native_luxury_watches"),
    "Unique Weapon Variant": ("unique-weapons", "native_unique_weapons"),
    "Yellow Box": ("yellow-loot-boxes", "native_yellow_loot_boxes"),
    "Magazine, Book, or Comic": ("magazine-collections", "native_reading_collectibles"),
    "Basketball Hoop": ("world-activities", "native_world_basketball_hoops"),
}

CARD_SETS = {
    "Los Santos Corkers": ("corkers", "corkers"),
    "Vice City Flamingos": ("flamingos", "flamingos"),
    "Liberty City Swingers": ("swingers", "swingers"),
    "Vice City Narcos": ("narcos", "narcos"),
    "Los Santos Panic": ("panic", "panic"),
    "Liberty City Penetrators": ("penetrators", "penetrators"),
    "Vice City Manatees": ("manatees", "manatees"),
    "Los Santos Pounders": ("pounders", "pounders"),
    "Liberty City Wrath": ("wrath", "wrath"),
    "Vice City Club de Futbol": ("clubfutbol", "futbol"),
    "B.A.M. Backyard Wrestling": ("bywrestling", "wrestling"),
    "America's Next Top Hooker": ("hooker", "top_hooker"),
    "Jack of Hearts": ("jack_of_hearts", "jack_of_hearts"),
    "Delights": ("delights", "delights"),
    "Nine1Nine": ("nine1nine", "nine1nine"),
    "Right Wing: America's Hero": ("amhero", "americas_hero"),
    "Ed Universe": ("eduni", "ed_comics"),
    "Legends of Ratface": ("ratface", "ratface"),
}


def card_person(text):
    return norm(text.translate(str.maketrans("", "", ".'’")))


def card_identity(marker, point, prefix, variants):
    person, sep, variant = marker["title"].rpartition(" - ")
    if not sep or not point["key"].startswith(prefix):
        return False
    words = point["key"][len(prefix):].split("_")
    if words[-1].isdigit():  # upstream disambiguates multiple placements of the same card
        words.pop()
    # Read the longest known colour suffix before comparing the person.
    wanted = card_person(person)
    for colour in variants:
        if words[-len(colour):] == colour:
            name = card_person(" ".join(words[:-len(colour)]))
            return (card_variant(" ".join(colour)) == card_variant(variant)
                    and (name == wanted or CARD_ALIASES.get(name) == wanted or CARD_ALIASES.get(wanted) == name))
    return False


def unique_closest(candidates):
    if not candidates:
        return None
    ranked = sorted(candidates)
    if len(ranked) > 1 and math.isclose(ranked[0][0], ranked[1][0], abs_tol=1e-6):
        return None
    return ranked[0][1]


def spatial_matches(markers, points, identity):
    """Keep mutual unique nearest pairs, excluding pins with two nearby source placements."""
    reverse = {point["key"]: [] for point in points}
    nearest = {}
    rejected = Counter()
    for marker in markers:
        distances = [(math.hypot(marker["wx"] - p["x"], marker["wy"] - p["y"]), p) for p in points]
        if sum(dist <= CLUSTER_RADIUS for dist, _ in distances) >= 2:
            rejected["cluster"] += 1
            continue
        candidates = [(dist, point["key"]) for dist, point in distances
                      if dist <= MAX_DISTANCE and identity(marker, point)]
        for dist, key in candidates:
            reverse[key].append((dist, marker["id"]))
        key = unique_closest(candidates)
        if key is None:
            rejected["tie" if candidates else "no match within 20 m"] += 1
        else:
            nearest[marker["id"]] = key
    by_key = {p["key"]: p for p in points}
    accepted = {}
    for marker_id, key in nearest.items():
        if unique_closest(reverse[key]) == marker_id:
            accepted[marker_id] = by_key[key]
        else:
            rejected["source contested"] += 1
    return accepted, rejected


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    data = Path(__file__).resolve().parents[1] / "assets" / "data"
    parser.add_argument("--native-dir", type=Path, help="read native-*.json from this directory instead of downloading")
    parser.add_argument("--mapgenie", type=Path, default=data / "mapgenie.json")
    parser.add_argument("--game-items", type=Path, default=data / "game_items.txt")
    parser.add_argument("--output", type=Path, default=data / "exact_positions.txt")
    args = parser.parse_args()

    sources = {}

    def points(file, layer):
        if file not in sources:
            filename = "native-" + file + ".json"
            if args.native_dir:
                content = (args.native_dir / filename).read_bytes()
            else:
                with urlopen(BASE_URL + filename, timeout=60) as response:
                    content = response.read()
            sources[file] = {group["key"]: group["markers"] for group in json.loads(content)}
        rows = sources[file][layer]
        if len({p["key"] for p in rows}) != len(rows):
            raise ValueError("Duplicate source keys in " + layer)
        return rows

    mapgenie = json.loads(args.mapgenie.read_text(encoding="utf-8-sig"))
    categories = {c["id"]: c["name"] for g in mapgenie["groups"] for c in g["categories"]}

    def pins(category):
        return [m for m in mapgenie["markers"] if categories[m["catId"]] == category]

    def report(category, accepted, rejected):
        reasons = ", ".join(f"{reason}: {count}" for reason, count in sorted(rejected.items()))
        print(f"{category}: {len(accepted)} accepted, {sum(rejected.values())} rejected"
              + (f" ({reasons})" if reasons else ""))

    items, _, _ = load_item_table(args.game_items)
    doubloons = {int(p["key"].removeprefix("doubloon_"), 16): p for p in points("doubloons", "native_doubloons")}
    doubloon_ids = {m["id"] for m in pins("Gold Doubloon")}
    joins = [(int(key.removeprefix("mg:")), doubloons[item])
             for item, (kind, key) in items.items() if kind == "c" and item in doubloons and key.startswith("mg:")]
    counts = Counter(marker_id for marker_id, _ in joins)
    result = {marker_id: point for marker_id, point in joins if marker_id in doubloon_ids and counts[marker_id] == 1}
    missing = len(doubloon_ids) - len(result)
    report("Gold Doubloon", result, {"no unique ID join": missing} if missing else {})

    cards, card_rejections = {}, Counter()
    variants = {tuple(norm(m["title"].rpartition(" - ")[2]).split())
                for m in mapgenie["markers"] if categories[m["catId"]] in CARD_SETS}
    variants = [list(v) for v in sorted(variants, key=lambda v: (-len(v), v)) if v]
    for category, (layer, key_prefix) in CARD_SETS.items():
        prefix = "card_" + key_prefix + "_"
        accepted, rejected = spatial_matches(pins(category), points("collectible-cards", "native_cards_" + layer),
                                             lambda m, p: card_identity(m, p, prefix, variants))
        cards.update(accepted)
        card_rejections.update(rejected)
    report("Collectible Cards", cards, card_rejections)
    result.update(cards)

    for category, (file, layer) in LAYERS.items():
        source = points(file, layer)
        if category == "Basketball Hoop":
            source = source + points("catalog-locations", layer)
        if file == "style-magazines":
            owner = category.split("'")[0].lower()
            source = [p for p in source if p["key"].startswith("style_magazine_" + owner + "_")]
        accepted, rejected = spatial_matches(pins(category), source, lambda _m, _p: True)
        report(category, accepted, rejected)
        result.update(accepted)

    with args.output.open("w", encoding="utf-8", newline="\r\n") as out:
        out.write("# Generated by scripts/build_exact_positions.py from GTAVIMap by jeanropke.\n")
        out.write("# Format: mg:<id> x y z source_key. See exact_positions.LICENSE.txt.\n")
        for marker_id, point in sorted(result.items()):
            out.write(f"mg:{marker_id} {point['x']} {point['y']} {point['z']} {point['key']}\n")


if __name__ == "__main__":
    main()
