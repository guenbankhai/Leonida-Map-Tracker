"""Build plain marker descriptions and prepend the reviewed safe codes and clues.

    python scripts/build_safe_codes.py [--check] [--data assets/data]
"""

import argparse
import json
import re
from pathlib import Path

from game_item_rules import safe_lines


DATA = Path(__file__).resolve().parents[1] / "assets" / "data"
FORMATS = {
    "en": ("Safe code: ", "The safe code changes each time.", "Code location: ", "Apartment safe clue: "),
    "fr": ("Code du coffre : ", "Le code du coffre varie.", "Code : ", "Indice pour le coffre de l'appartement : "),
    "vi": ("Mã két: ", "Mã két thay đổi mỗi lần.", "Mã ở: ", "Manh mối về két trong căn hộ: "),
}
CODE_PATTERN = r"[0-9]{4,6}"
# Keep the intro short enough to leave room in the four-line popup body.
MAX_INTRO_LENGTH = 90


LINK = re.compile(r"\[([^\]\n]+)\]\((?:[^()\n]|\([^()\n]*\))*\)")
ITALIC = re.compile(r"(?<!\w)([_*])([^\n]+?)\1(?!\w)")
URL = re.compile(r"(?i)<?(?:[a-z][a-z0-9+.-]*://|www\.)[^\s<>]+>?")
LINK_ONLY_LABELS = {"safe", "here", "link", "this pin", "coffre", "ici", "lien", "két", "tại đây"}
VALUABLE_HEADINGS = {"Key Valuables:", "Butin principal :", "Chiến lợi phẩm chính:"}


def plain_description(description, operation=False):
    lines = []
    for line in description.splitlines():
        line = line.replace("**", "").strip()
        label = re.sub(r"^[-*+]\s+", "", line)
        link = LINK.fullmatch(label)
        if (link and link[1].strip().casefold() in LINK_ONLY_LABELS
                or operation and line == "- Sécurité"):
            continue
        line = re.sub(r"^#{1,6}\s+", "", line)
        had_text = bool(line)
        line = URL.sub("", LINK.sub(r"\1", line)).strip()
        line = ITALIC.sub(r"\2", line)
        if (had_text and not line) or line in {"-", "*", "+"}:
            continue
        if line or (lines and lines[-1]):
            lines.append(line)
    while lines and (not lines[-1] or lines[-1] in VALUABLE_HEADINGS):
        lines.pop()
    return "\n".join(lines)


def operation_safes(dataset):
    return [(operation[3:], safe[3:]) for _, operation, safe in
            (line.split() for line in safe_lines(dataset))]


def load_intros(path):
    intros = {}
    for line_no, line in enumerate(path.read_text(encoding="utf-8-sig").splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        fields = [field.strip() for field in line.split("|")]
        where = f"{path}:{line_no}"
        if len(fields) != 7:
            raise ValueError(f"{where}: expected seven fields")
        key, code, en, fr, vi, source, method = fields
        if not re.fullmatch(r"mg:[0-9]+", key) or key[3:] in intros:
            raise ValueError(f"{where}: invalid or duplicate marker ID {key}")
        if not source or not method or not (code in {"random", "-"} or re.fullmatch(CODE_PATTERN, code)):
            raise ValueError(f"{where}: missing source or match method, or invalid code")
        if (any((en, fr, vi)) or code in {"random", "-"}) and not all((en, fr, vi)):
            raise ValueError(f"{where}: clue needs English, French and Vietnamese text")

        translated = {}
        for lang, clue in zip(FORMATS, (en, fr, vi)):
            fixed_label, random_text, clue_label, apartment_label = FORMATS[lang]
            if code == "-":
                intro = f"{apartment_label}{clue}."
            else:
                intro = random_text if code == "random" else f"{fixed_label}{code}."
                if clue:
                    intro += f" {clue_label}{clue}."
            if len(intro) > MAX_INTRO_LENGTH:
                raise ValueError(f"{where}: {lang} intro exceeds {MAX_INTRO_LENGTH} characters")
            translated[lang] = intro
        intros[key[3:]] = translated
    if not intros:
        raise ValueError(f"{path}: no safe codes or clues")
    return intros


def prepend_intro(description, intro, lang):
    fixed_label, random_text, _, apartment_label = FORMATS[lang]
    fixed = re.escape(fixed_label) + CODE_PATTERN + r"\."
    while description:
        first, _, rest = description.partition("\n\n")
        if not (re.match(fixed, first) or first.startswith((random_text, apartment_label))):
            break
        description = rest
    return f"{intro}\n\n{description}" if description else intro


def apply_descriptions(markers, intros, lang, operations):
    missing = sorted(intros.keys() - markers.keys())
    if missing:
        raise ValueError(f"{lang}: missing markers {', '.join('mg:' + key for key in missing)}")
    linked_intros = {}
    for operation, safe in operations:
        if safe in intros:
            linked_intros.setdefault(operation, []).append(intros[safe][lang])
    missing = linked_intros.keys() - markers.keys()
    if missing:
        raise ValueError(f"{lang}: missing operation markers {', '.join(sorted(missing))}")
    operation_ids = {operation for operation, _ in operations}
    changed = False
    for key, marker in markers.items():
        before = marker.get("desc", "")
        after = plain_description(before, key in operation_ids)
        if key in intros:
            after = prepend_intro(after, intros[key][lang], lang)
        if key in linked_intros:
            after = prepend_intro(after, "\n\n".join(linked_intros[key]), lang)
        if before != after:
            marker["desc"] = after
            changed = True
    return changed


def apply_to_mapgenie(dataset, intros):
    markers = {str(marker["id"]): marker for marker in dataset["markers"]}
    return apply_descriptions(markers, intros, "en", operation_safes(dataset))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", type=Path, default=DATA)
    parser.add_argument("--check", action="store_true", help="verify the shipped descriptions without writing")
    args = parser.parse_args()

    try:
        intros = load_intros(args.data / "safe_codes.txt")
        outputs = {}
        mapgenie = json.loads((args.data / "mapgenie.json").read_bytes())
        operations = operation_safes(mapgenie)
        languages = {lang: args.data / f"markers.{lang}.json" for lang in FORMATS if lang != "en"}
        languages.update({path.name[8:-5]: path for path in args.data.glob("markers.*.json")})
        for lang, path in {"en": args.data / "mapgenie.json", **languages}.items():
            name = path.name
            if lang == "en":
                document = mapgenie
                changed = apply_to_mapgenie(document, intros)
                repeat_changed = apply_to_mapgenie(document, intros)
                options = {"separators": (",", ":")}
            else:
                document = json.loads(path.read_bytes())
                localized_intros = intros if lang in FORMATS else {}
                localized_operations = operations if lang in FORMATS else []
                changed = apply_descriptions(document.get("markers", {}), localized_intros, lang, localized_operations)
                repeat_changed = apply_descriptions(document.get("markers", {}), localized_intros, lang, localized_operations)
                options = {"indent": 1, "sort_keys": True}
            if repeat_changed:
                raise ValueError(f"{name}: repeated safe-code injection changed descriptions")
            if changed:
                outputs[path] = json.dumps(document, ensure_ascii=False, **options) + "\n"
    except (OSError, ValueError, KeyError, TypeError) as error:
        parser.exit(1, f"{error}\n")

    if args.check and outputs:
        stale = ", ".join(path.name for path in outputs)
        parser.exit(1, f"Regenerate {stale} with scripts/build_safe_codes.py\n")
    for path, contents in outputs.items():
        path.write_text(contents, encoding="utf-8")
    print(f"Checked plain descriptions and {len(intros)} reviewed safe codes in EN, FR and VI.")


if __name__ == "__main__":
    main()
