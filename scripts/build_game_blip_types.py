"""Build data/game_blip_types.txt from blip_probe.txt and MapGenie's world coordinates."""

import argparse
import json
import math
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MAX_DISTANCE = 15.0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("probe", type=Path, help="path to blip_probe.txt")
    args = parser.parse_args()

    data_dir = ROOT / "assets" / "data"
    data = json.loads((data_dir / "mapgenie.json").read_text(encoding="utf-8"))
    categories = {c["id"]: c["name"] for group in data["groups"] for c in group["categories"]}
    markers = [(m["wx"], m["wy"], m["catId"]) for m in data["markers"]]

    sprite_categories = {}
    for line in args.probe.read_text(encoding="utf-8-sig").splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        fields = line.split()
        sprite = int(fields[3], 16)
        x, y = map(float, fields[4:6])
        if not sprite or (x, y) == (0, 0) or abs(x) == 50000 or abs(y) == 50000:
            continue

        distance, category = min((math.hypot(mx - x, my - y), cat) for mx, my, cat in markers)
        sprite_categories.setdefault(sprite, set()).add(category if distance <= MAX_DISTANCE else None)

    accepted = sorted((sprite, next(iter(ids))) for sprite, ids in sprite_categories.items()
                      if len(ids) == 1 and None not in ids)
    (data_dir / "game_blip_types.txt").write_text(
        "".join(f"{sprite:08X} {category}\n" for sprite, category in accepted),
        encoding="utf-8", newline="\r\n")
    print(f"{len(accepted)} sprites")
    for sprite, category in accepted:
        print(f"{sprite:08X} {category} {categories[category]}")


if __name__ == "__main__":
    main()
