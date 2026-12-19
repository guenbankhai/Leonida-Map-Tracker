"""Mark as collected the MapGenie markers a story save reports as done.

Input is the JSON written by LootGoblinTracker's server/save_parser_bridge.py for a COPY of a
save (it decrypts and reads the save with Save Garage's engine; neither project is part of
this repository, see LISEZMOI-FR.md). This script only reads that JSON and never touches a save.

What is matched, each rule checked against markers already marked by hand:
  - collectibles: through data/game_items.txt (direct items, and sets once complete)
  - gang operations: through data/game_items.txt
  - magazines: the game has one entry per magazine title, found at any of its locations, so
    every location marker of a found title is marked
  - robberies: same name as the marker
  - stunts: the save's stunt hash has an exact position in Save Garage's places.json
    (jeanropke's interactive map data); the nearest marker of the same stunt type is taken

Without --apply nothing is written. Run it with the game closed.
"""

import argparse
import collections
import json
import math
import re
import shutil
from pathlib import Path

import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))  # also when run with python -I
from game_item_rules import joaat, load_item_table, norm  # noqa: E402

# Game magazine topic (collectiblemagazine<topic>) -> titles of its markers on the map.
# conspiracy/prepper could not be told apart yet (11:59 and Foiled): left out until one is found.
MAGAZINE_TITLES = {
    "cars": ("Drive Shaft", "DriveShaft"),
    "fishing": ("Off the Hook",),
    "fitness": ("Body Copy",),
    "guns": ("Trigger Happy",),
    "wealth": ("High Rollerz",),
    "superrich": ("Pêche",),
    "spanishgossip": ("¡Bombazo!",),
    "femaleporno": ("Endowed",),
    "maleporno": ("Manly Gaze",),
}
STUNT_CATEGORIES = {"stunt-jumps": "Stunt Jump", "under-bridges": "Under the Bridge", "knife-flights": "Knife Flight"}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--parsed", required=True, help="JSON output of save_parser_bridge.py")
    parser.add_argument("--places", required=True, help="ui/map/places.json of Save Garage")
    parser.add_argument("--items", required=True, help="data/game_items.txt")
    parser.add_argument("--mapgenie", required=True, help="installed mapgenie.json")
    parser.add_argument("--progress", required=True, help="installed progress.json")
    parser.add_argument("--apply", action="store_true", help="write progress.json (a .bak copy is made first)")
    args = parser.parse_args()

    parsed = json.loads(Path(args.parsed).read_text(encoding="utf-8"))
    places = json.loads(Path(args.places).read_text(encoding="utf-8"))
    mapgenie = json.loads(Path(args.mapgenie).read_text(encoding="utf-8"))
    reading = {}
    table, sets, set_members = load_item_table(args.items, reading)
    progress_path = Path(args.progress)
    progress = json.loads(progress_path.read_text(encoding="utf-8"))
    collected = progress.get("collected", [])
    already = set(collected)

    categories = {c["id"]: (g["name"], c["name"]) for g in mapgenie["groups"] for c in g["categories"]}
    by_key = {"mg:%d" % m["id"]: m for m in mapgenie["markers"]}
    header = parsed.get("header") or {}
    print("save: slot %s, \"%s\", story %.1f %%" % (header.get("slot"), header.get("title"), header.get("percent") or 0))

    matched = []   # (rule, what the save says, marker)
    unmatched = collections.Counter()
    found_hashes = set()
    for item in parsed.get("items", []):
        category, item_hash = item.get("category"), int(item["hash"], 16)
        if category in ("collectible", "gang_operation"):
            found_hashes.add(item_hash)
            kind, key = table.get(item_hash, (None, None))
            if kind in ("c", "w", "g", "k"):
                matched.extend((category, item.get("name") or "%08x" % item_hash, by_key[pin])
                               for pin in reading.get(key, (key,)) if pin in by_key)
            elif kind is None or kind == "p":
                unmatched["%s (%s)" % (category, key or "unknown id")] += 1
        elif category == "robbery_location":
            hits = [m for m in mapgenie["markers"]
                    if categories[m["catId"]][0] == "Robberies" and norm(m["title"]) == norm(item.get("name", ""))]
            if len(hits) == 1:
                matched.append(("robbery", item["name"], hits[0]))
            else:
                unmatched["robbery (no single marker of that name)"] += 1
        elif category == "stunts":
            target = None
            for sg_category, mg_category in STUNT_CATEGORIES.items():
                points = places["pts"].get(sg_category, {})
                for index, key in points.get("k", {}).items():
                    if int(str(key), 16) != item_hash:
                        continue
                    x, y = points["p"][3 * int(index)], points["p"][3 * int(index) + 1]
                    near = sorted((math.hypot(m["wx"] - x, m["wy"] - y), m["id"], m) for m in mapgenie["markers"]
                                  if categories[m["catId"]][1] == mg_category)
                    if near and near[0][0] <= 100.0:
                        target = (points.get("t", {}).get(index, "%08x" % item_hash), near[0][2])
            if target:
                matched.append(("stunt", target[0], target[1]))
            else:
                unmatched["stunt (no position or no marker within 100 m)"] += 1
        else:
            unmatched["%s (not linked to the map)" % category] += 1

    for name, members in set_members.items():
        if members and all(h in found_hashes for h in members):
            matched += [("set " + name, "all %d found" % len(members), by_key[k]) for k in sets[name] if k in by_key]

    for topic, titles in MAGAZINE_TITLES.items():
        item_hash = joaat("collectiblemagazine" + topic)
        if item_hash not in found_hashes or table.get(item_hash, (None, ""))[1].startswith("reading:"):
            continue
        for marker in mapgenie["markers"]:
            if categories[marker["catId"]][1] != "Magazine, Book, or Comic":
                continue
            if re.sub(r"\s+\d+$", "", marker["title"]) in titles:
                matched.append(("magazine", topic, marker))

    new, seen = [], set()
    for rule, label, marker in matched:
        key = "mg:%d" % marker["id"]
        if key not in already and key not in seen:
            seen.add(key)
            new.append((rule, label, marker))
    print("matched to a marker: %d (new: %d)" % (len({m["id"] for _r, _l, m in matched}), len(new)))
    for rule, count in sorted(collections.Counter(r for r, _l, _m in new).items()):
        print("  +%d  %s" % (count, rule))
    for rule, label, marker in new:
        print("    [%s] %s  ->  %s [%s]" % (rule, label, marker["title"], categories[marker["catId"]][1]))
    print("in the save but not linked to one marker:")
    for reason, count in unmatched.most_common():
        print("    %d x %s" % (count, reason))

    if not args.apply:
        print("dry run: nothing written (use --apply)")
        return
    if not new:
        print("nothing to add")
        return
    backup = progress_path.with_name(progress_path.name + ".before-save-import.bak")
    if not backup.exists():
        shutil.copy2(progress_path, backup)
    collected += ["mg:%d" % marker["id"] for _rule, _label, marker in new]
    progress["collected"] = collected
    progress_path.write_text(json.dumps(progress, ensure_ascii=False, separators=(",", ":")), encoding="utf-8")
    print("written: %d keys added, backup at %s" % (len(new), backup))


if __name__ == "__main__":
    main()
