"""The spatial join leaves ambiguous or distant pins at their original positions."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from build_exact_positions import spatial_matches  # noqa: E402


class ExactPositions(unittest.TestCase):
    def match(self, pin_xs, source_xs):
        pins = [{"id": i, "wx": x, "wy": 0} for i, x in enumerate(pin_xs)]
        sources = [{"key": str(i), "x": x, "y": 0} for i, x in enumerate(source_xs)]
        return spatial_matches(pins, sources, lambda _pin, _source: True)

    def test_limit_and_tie(self):
        self.assertEqual(set(self.match([0], [20])[0]), {0})
        self.assertFalse(self.match([0], [20.1])[0])
        self.assertEqual(self.match([0], [-10, 10])[1], {"tie": 1})

    def test_cluster_cannot_reassign_its_sources(self):
        accepted, rejected = self.match([0, 10], [-3, 4])
        self.assertFalse(accepted)
        self.assertEqual(rejected, {"cluster": 1, "source contested": 1})
