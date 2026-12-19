"""Prepend the reviewed safe codes and clues to the shipped marker descriptions.

    python scripts/build_safe_codes.py [--check] [--data assets/data]
"""

import argparse
import json
import re
from pathlib import Path


DATA = Path(__file__).resolve().parents[1] / "assets" / "data"
FORMATS = {
    "en": ("Safe code: ", "The safe code changes each time.", "Code location: ", "Apartment safe clue: "),
    "fr": ("Code du coffre : ", "Le code du coffre varie.", "Code : ", "Indice pour le coffre de l'appartement : "),
    "vi": ("Mã két: ", "Mã két thay đổi mỗi lần.", "Mã ở: ", "Manh mối về két trong căn hộ: "),
}
CODE_PATTERN = r"[0-9]{4,6}"
# Keep the intro short enough to leave room in the four-line popup body.
MAX_INTRO_LENGTH = 90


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


def apply_descriptions(markers, intros, lang):
    missing = sorted(intros.keys() - markers.keys())
    if missing:
        raise ValueError(f"{lang}: missing markers {', '.join('mg:' + key for key in missing)}")
    changed = False
    for key, translated in intros.items():
        marker = markers[key]
        before = marker.get("desc", "")
        after = prepend_intro(before, translated[lang], lang)
        if before != after:
            marker["desc"] = after
            changed = True
    return changed


def apply_to_mapgenie(dataset, intros):
    markers = {str(marker["id"]): marker for marker in dataset["markers"]}
    return apply_descriptions(markers, intros, "en")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", type=Path, default=DATA)
    parser.add_argument("--check", action="store_true", help="verify the shipped descriptions without writing")
    args = parser.parse_args()

    try:
        intros = load_intros(args.data / "safe_codes.txt")
        outputs = {}
        for lang in FORMATS:
            name = "mapgenie.json" if lang == "en" else f"markers.{lang}.json"
            path = args.data / name
            document = json.loads(path.read_bytes())
            if lang == "en":
                changed = apply_to_mapgenie(document, intros)
                repeat_changed = apply_to_mapgenie(document, intros)
                options = {"separators": (",", ":")}
            else:
                changed = apply_descriptions(document["markers"], intros, lang)
                repeat_changed = apply_descriptions(document["markers"], intros, lang)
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
    print(f"Checked {len(intros)} safe pin descriptions in EN, FR and VI.")


if __name__ == "__main__":
    main()
