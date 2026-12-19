import collections
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from build_game_item_map import (
    DATA, JASON_STYLE_CATEGORY, READING_MAP_CATEGORY, magazine_matches, pool_route, read_categories, reading_groups,
)
from game_item_rules import load_item_table


class MagazinePinsTest(unittest.TestCase):
    def test_unnamed_jason_ids_route_by_game_category(self):
        _, categories = read_categories(DATA / "collectable_categories.txt")
        ids = ("4E590C48", "5E1FABD5", "ADBF8B5B", "DDC7AB2B", "E219F40F", "F288D4AD")
        for hex_id in ids:
            with self.subTest(hex_id=hex_id):
                self.assertEqual(categories[hex_id], JASON_STYLE_CATEGORY)
                self.assertEqual(pool_route(int(hex_id, 16), "Unnamed collectible #1", categories),
                                 ("jason_style", None, "Jason's Magazine Style"))
        self.assertEqual(pool_route(0, "Unnamed collectible #1", categories)[0], "misc")

    def test_generated_table_has_all_45_magazines_as_direct_rules(self):
        game_data = ROOT / "assets" / "data"
        mapgenie = json.loads((game_data / "mapgenie.json").read_text(encoding="utf-8"))
        categories = {c["id"]: (g["name"], c["name"]) for g in mapgenie["groups"] for c in g["categories"]}
        matches = magazine_matches(DATA / "magazine_pins.txt", mapgenie, categories)
        self.assertEqual(collections.Counter(pool for pool, _ in matches.values()),
                         {"jason_style": 13, "lucia_style": 15, "tattoo": 17})
        rows = (game_data / "game_items.txt").read_text(encoding="ascii").splitlines()
        by_hash = collections.defaultdict(list)
        for row in rows:
            if row and not row.startswith(("#", "@", "=", "+", "&")):
                hex_id, kind, key, *_ = row.split()
                by_hash[int(hex_id, 16)].append((kind, key))
        for item_hash, (_, key) in matches.items():
            self.assertEqual(by_hash[item_hash], [("c", key)], f"{item_hash:08X}")

    def test_reading_groups_cover_only_reading_pins(self):
        game_data = ROOT / "assets" / "data"
        mapgenie = json.loads((game_data / "mapgenie.json").read_text(encoding="utf-8"))
        categories = {c["id"]: (g["name"], c["name"]) for g in mapgenie["groups"] for c in g["categories"]}
        expected, ungrouped = reading_groups(DATA / "reading_pins.txt", mapgenie, categories)
        reading = {}
        items, _, _ = load_item_table(game_data / "game_items.txt", reading)
        self.assertEqual(ungrouped, {})
        self.assertEqual(reading, {f"reading:{h:08X}": keys for h, keys in expected.items() if keys})
        self.assertEqual(collections.Counter(map(len, reading.values())), {1: 6, 2: 7, 3: 4, 4: 7})
        self.assertEqual({key for keys in reading.values() for key in keys},
                         {f"mg:{m['id']}" for m in mapgenie["markers"] if categories[m["catId"]][1] == READING_MAP_CATEGORY})
        for item_hash in expected:
            self.assertEqual(items[item_hash], ("c", f"reading:{item_hash:08X}"))

    def test_save_import_prefers_verified_reading_titles_to_legacy_names(self):
        game_data = ROOT / "assets" / "data"
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder)
            progress = path / "progress.json"
            progress.write_text('{"collected":[]}', encoding="ascii")
            (path / "save.json").write_text('{"items":[{"category":"collectible","hash":"34C31CDA"}]}',
                                            encoding="ascii")
            (path / "places.json").write_text("{}", encoding="ascii")
            subprocess.run([sys.executable, "-X", "utf8", str(ROOT / "scripts" / "import_save_progress.py"),
                            "--parsed", str(path / "save.json"), "--places", str(path / "places.json"),
                            "--items", str(game_data / "game_items.txt"), "--mapgenie", str(game_data / "mapgenie.json"),
                            "--progress", str(progress), "--apply"], check=True, capture_output=True)
            self.assertEqual(json.loads(progress.read_text(encoding="utf-8"))["collected"],
                             ["mg:1091841", "mg:1091842", "mg:1091843"])


if __name__ == "__main__":
    unittest.main()
