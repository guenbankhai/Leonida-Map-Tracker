import json
import math
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from build_dive_treasures import DATA, membership


class DiveTreasureTests(unittest.TestCase):
    def test_generated_membership_covers_each_child_once(self):
        mapgenie = json.loads((DATA / "mapgenie.json").read_text(encoding="utf-8-sig"))
        groups = membership(mapgenie)
        self.assertEqual(sorted(len(children) for _, children in groups), [4, 5, 5, 6, 6, 6, 6, 7])
        expected = {f"mg:{child['id']}": f"mg:{site['id']}"
                    for site, children in groups for child in children}
        self.assertEqual(len(expected), 45)
        actual, sources = {}, set()
        for line in (DATA / "dive_treasures.txt").read_text(encoding="utf-8").splitlines():
            if line.startswith("#"):
                continue
            parent, child, *position = line.split()
            self.assertNotIn(child, actual)
            actual[child] = parent
            if parent == "mg:1098980":  # Ocio has no verified depths.
                self.assertFalse(position)
            else:
                x, y, z, source = position
                self.assertTrue(all(math.isfinite(float(v)) for v in (x, y, z)))
                self.assertNotIn(source, sources)
                sources.add(source)
        self.assertEqual(actual, expected)
        self.assertEqual(len(sources), 41)
        self.assertNotIn("kenton_relic_gold_bracelet_burg_facility_2", sources)
