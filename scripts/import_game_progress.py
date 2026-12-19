"""Mark as collected the MapGenie markers a tracker plugin's feed reports as found.

Some tracker plugins announce every item the game reports as found, as JSON datagrams on
UDP 127.0.0.1:8766 ({"type":"progress_update","item_hash":"0x...",...}), when a save loads.
The mod listens to that feed itself; this script does the same from a capture of it (one
JSON object per line), for a one-off catch-up with the game closed:

  1. read the capture,
  2. look every announced id up in data/game_items.txt (direct items, and sets once complete),
  3. add the matching progress keys to progress.json (never removes any).

Without --apply nothing is written. Run it with the game closed: the mod keeps the progress
in memory and would overwrite the file on its next save.
"""

import argparse
import collections
import json
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))  # also when run with python -I
from game_item_rules import load_item_table  # noqa: E402


def read_found(feed_path):
    """Return the set of ids announced by the progress_update lines of the capture."""
    found = set()
    for line in Path(feed_path).read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line:
            continue
        try:
            message = json.loads(line)
        except json.JSONDecodeError:
            continue
        if message.get("type") == "progress_update":
            found.add(int(message["item_hash"], 16) & 0xFFFFFFFF)
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--feed", required=True, help="capture of the UDP feed, one JSON object per line")
    parser.add_argument("--items", required=True, help="data/game_items.txt")
    parser.add_argument("--mapgenie", required=True, help="installed mapgenie.json")
    parser.add_argument("--progress", required=True, help="installed progress.json")
    parser.add_argument("--apply", action="store_true", help="write progress.json (a .bak copy is made first)")
    args = parser.parse_args()

    found = read_found(args.feed)
    reading = {}
    table, sets, set_members = load_item_table(args.items, reading)
    mapgenie = json.loads(Path(args.mapgenie).read_text(encoding="utf-8"))
    categories = {c["id"]: (g["name"], c["name"]) for g in mapgenie["groups"] for c in g["categories"]}
    by_key = {"mg:%d" % m["id"]: m for m in mapgenie["markers"]}
    progress_path = Path(args.progress)
    progress = json.loads(progress_path.read_text(encoding="utf-8"))
    collected = progress.get("collected", [])
    already = set(collected)

    keys, unmatched = [], collections.Counter()
    for item_hash in sorted(found):
        kind, key = table.get(item_hash, (None, None))
        if kind in ("c", "w", "g", "k"):
            keys.extend(pin for pin in reading.get(key, (key,)) if pin in by_key)
        elif kind == "p":
            unmatched["no name in common with the map (%s)" % key] += 1
        elif kind is None:
            unmatched["id not in the table"] += 1
    for name, members in set_members.items():
        if members and all(h in found for h in members):
            keys += [k for k in sets[name] if k in by_key]

    new = [k for k in dict.fromkeys(keys) if k not in already]
    print("ids announced as found: %d" % len(found))
    print("matched to a marker: %d (new: %d)" % (len(set(keys)), len(new)))
    for (group, category), count in sorted(collections.Counter(categories[by_key[k]["catId"]] for k in new).items()):
        print("  +%d  %s / %s" % (count, group, category))
    for key in new:
        print("    %s [%s]" % (by_key[key]["title"], categories[by_key[key]["catId"]][1]))
    print("announced but not linked to one marker:")
    for reason, count in unmatched.most_common():
        print("    %d x %s" % (count, reason))

    if not args.apply:
        print("dry run: nothing written (use --apply)")
        return
    if not new:
        print("nothing to add")
        return
    backup = progress_path.with_name(progress_path.name + ".before-game-import.bak")
    if not backup.exists():
        shutil.copy2(progress_path, backup)
    progress["collected"] = collected + new
    progress_path.write_text(json.dumps(progress, ensure_ascii=False, separators=(",", ":")), encoding="utf-8")
    print("written: %d keys added, backup at %s" % (len(new), backup))


if __name__ == "__main__":
    main()
