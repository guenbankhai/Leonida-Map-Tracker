import copy
import json
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from build_safe_codes import (DATA, apply_descriptions, apply_to_mapgenie, load_intros,
                              operation_safes, plain_description)


class MarkerDescriptions(unittest.TestCase):
    def test_plain_description(self):
        raw = ("## Notes\n**Location:** by the _back door_\n"
               "- [Safe](https://mapgenie.io/map?locationIds=123)\n"
               "- [Gutterball Shotgun](https://mapgenie.io/map(a)?locationIds=124)\n"
               "https://example.test/resource\n"
               "Try [the next route](https://example.test/route) after dark.")
        expected = ("Notes\nLocation: by the back door\n- Gutterball Shotgun\n"
                    "Try the next route after dark.")
        self.assertEqual(plain_description(raw), expected)
        self.assertEqual(plain_description(expected), expected)
        self.assertEqual(plain_description("**Key Valuables:**\n- [Safe](https://example.test/)"), "")
        self.assertEqual(plain_description("Keep the plain_text and [square brackets]."),
                         "Keep the plain_text and [square brackets].")

    def test_operation_headers_are_shipped_and_idempotent(self):
        dataset = json.loads((DATA / "mapgenie.json").read_bytes())
        intros = load_intros(DATA / "safe_codes.txt")
        links = operation_safes(dataset)
        self.assertIn(("1091956", "1090323"), links)
        self.assertIn(("1091988", "1090333"), links)
        reviewed = [(operation, safe) for operation, safe in links if safe in intros]
        self.assertEqual(len(reviewed), 17)
        for lang in ("en", "fr", "vi"):
            if lang == "en":
                markers = {str(m["id"]): m for m in dataset["markers"]}
            else:
                markers = json.loads((DATA / f"markers.{lang}.json").read_bytes())["markers"]
            with self.subTest(lang=lang):
                for operation, safe in reviewed:
                    self.assertTrue(markers[operation]["desc"].startswith(intros[safe][lang] + "\n\n"))
                self.assertIn("0300", markers["1091956"]["desc"].split("\n\n")[0])
                body = markers["1091988"]["desc"].split("\n\n")[1]
                self.assertEqual(len(body.splitlines()), 1)
                self.assertNotIn("Safe", body)

                test_markers = copy.deepcopy(markers)
                first = test_markers["1091956"]
                _, _, body = first["desc"].partition("\n\n")
                first["desc"] = body
                second = test_markers["1091988"]
                second["desc"] = intros["1090333"][lang] + "\n\n" + second["desc"]
                if lang == "en":
                    test_dataset = {**dataset, "markers": list(test_markers.values())}
                    self.assertTrue(apply_to_mapgenie(test_dataset, intros))
                    self.assertFalse(apply_to_mapgenie(test_dataset, intros))
                else:
                    self.assertTrue(apply_descriptions(test_markers, intros, lang, links))
                    self.assertFalse(apply_descriptions(test_markers, intros, lang, links))
                self.assertEqual(test_markers, markers)


if __name__ == "__main__":
    unittest.main()
