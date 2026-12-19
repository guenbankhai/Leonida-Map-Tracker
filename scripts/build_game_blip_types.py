"""Suggest Services sprite mappings from blip_probe.txt and MapGenie world coordinates."""

import argparse
import json
import math
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MAX_DISTANCE = 15.0
# Confirmed at all three observed Pay 'N' Spray positions.
REVIEWED_SERVICES = {0x40523E2E: 29029}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("probe", type=Path, help="path to blip_probe.txt")
    args = parser.parse_args()

    data_dir = ROOT / "assets" / "data"
    data = json.loads((data_dir / "mapgenie.json").read_text(encoding="utf-8"))
    categories = {c["id"]: c["name"] for group in data["groups"] for c in group["categories"]}
    markers = [(m["wx"], m["wy"], m["catId"]) for m in data["markers"]]

    services = {int(cat) for cat, mode in
                (line.split() for line in (data_dir / "pin_modes.txt").read_text().splitlines()
                 if line and not line.startswith("#")) if mode == "0"}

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

    candidates = {sprite: next(iter(ids)) for sprite, ids in sprite_categories.items()
                  if len(ids) == 1 and ids <= services}
    candidates.update(REVIEWED_SERVICES)
    print(f"{len(candidates)} candidates. Verify the stock labels before updating game_blip_types.txt.")
    for sprite, category in sorted(candidates.items()):
        print(f"{sprite:08X} {category} {categories[category]}")


if __name__ == "__main__":
    main()
