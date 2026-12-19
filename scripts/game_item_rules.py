"""Matching rules between the game's collectible ids and MapGenie markers.

Shared by build_game_item_map.py (which builds data/game_items.txt) and the import scripts.
Each rule was checked in game against markers already marked by hand:
  - collectible cards: same person name, colour matched on its last word
  - unique weapon variants: marker title starts with the game name
  - cocaine flamingos: "Cocaine Flamingo N" is the N-th flamingo id, in id-name order
  - book swaps: "Book Swap N" is collectiblelibrarybook00N
  - illegal operations: same name as the marker
  - Kenton's treasures: the game numbers them 1-30 without names, so they only count as a
    block: once all 30 are found, the 30 treasures listed by the five Spanish wrecks and
    those five wreck markers are marked together
"""

import collections
import math
import re
import unicodedata

CARD_ALIASES = {"rightwing": "right wing", "junior taufua": "tusi taufua"}
# Treasure names as written in the wreck descriptions -> title of the treasure marker.
TREASURE_ALIASES = {"cermonial knife": "ceremonial knife", "santa eulalia bell": "sierra santa bell"}
KENTON_SET = "kenton_wrecks"
# Name of an illegal operation in Save Garage -> title of its marker, when they differ.
OPERATION_ALIASES = {"m7 compound": "nova auto junkyard"}


def kenton_block(table, mapgenie):
    """Return (hashes of "Kenton's Treasure #N", markers of the wrecks listing treasures and of those treasures)."""
    categories = {c["id"]: c["name"] for g in mapgenie["groups"] for c in g["categories"]}
    hashes = [h for h, name in table if re.fullmatch(r"Kenton's Treasure #\d+", name)]
    treasures = collections.defaultdict(list)
    for marker in mapgenie["markers"]:
        if categories[marker["catId"]] == "Kenton's Treasure":
            treasures[norm(marker["title"])].append(marker)
    markers, listed = [], 0
    for wreck in mapgenie["markers"]:
        if categories[wreck["catId"]] != "Shipwreck":
            continue
        names = re.findall(r"^- (.+)$", wreck["desc"], re.M)
        if not names:
            continue
        markers.append(wreck)
        for name in names:
            listed += 1
            key = norm(name)
            hits = treasures.get(TREASURE_ALIASES.get(key, key), [])
            if len(hits) != 1:
                return hashes, []
            markers.append(hits[0])
    return hashes, markers if listed == len(hashes) else []


def norm(text):
    text = unicodedata.normalize("NFKD", text).encode("ascii", "ignore").decode().lower()
    return re.sub(r"[^a-z0-9]+", " ", text).strip()


def card_variant(text):
    return (norm(text).split() or ["standard"])[-1]


def build_matches(table, found, mapgenie):
    categories = {c["id"]: (g["name"], c["name"]) for g in mapgenie["groups"] for c in g["categories"]}
    names = collections.defaultdict(list)
    for item_hash, name in table:
        names[item_hash].append(name)

    def markers_of(category_name):
        return [m for m in mapgenie["markers"] if categories[m["catId"]][1] == category_name]

    cards = collections.defaultdict(list)
    for marker in mapgenie["markers"]:
        if categories[marker["catId"]][0] == "Collectible Cards":
            person, _, variant = marker["title"].rpartition(" - ")
            cards[norm(person)].append((variant, marker))
    weapons = markers_of("Unique Weapon Variant")
    flamingo_order = [name for _hash, name in table if name.startswith("pinkflamingoslocation")]
    flamingos = {m["title"]: m for m in markers_of("Cocaine Flamingo")}
    books = {m["title"]: m for m in markers_of("Book Swap")}
    operations = collections.defaultdict(list)
    for marker in mapgenie["markers"]:
        if categories[marker["catId"]][0] == "Illegal Operations":
            operations[norm(marker["title"])].append(marker)

    matched, unmatched = [], []
    for item_hash, category in found.items():
        name = (names.get(item_hash) or [None])[0]
        if name is None:
            unmatched.append((category, hex(item_hash)))
            continue
        marker = None
        if category == "gang_operations":
            hits = operations.get(OPERATION_ALIASES.get(norm(name), norm(name)), [])
            marker = hits[0] if len(hits) == 1 else None
        elif category == "weapons":
            key = norm(name)
            hits = [m for m in weapons if norm(m["title"]) == key or norm(m["title"]).startswith(key + " ")]
            marker = hits[0] if len(hits) == 1 else None
        elif name.startswith("pinkflamingoslocation"):
            title = "Cocaine Flamingo %02d" % (flamingo_order.index(name) + 1)
            marker = flamingos.get(title)
        elif re.fullmatch(r"collectiblelibrarybook\d+", name):
            marker = books.get("Book Swap %d" % int(name[-3:]))
        elif category == "collectibles" and not re.search(r"\d+[a-d]?$", name):
            person, variant = re.fullmatch(r"(.*?)(?: \(([^)]+)\))?", name).groups()
            key = norm(person)
            candidates = cards.get(key) or cards.get(CARD_ALIASES.get(key, ""), [])
            wanted = norm(variant) if variant else "standard"
            hits = [m for v, m in candidates if card_variant(v) == wanted]
            if not hits and not variant and len(candidates) == 1:
                hits = [candidates[0][1]]
            marker = hits[0] if len(hits) == 1 else None
        if marker:
            matched.append((name, marker, categories[marker["catId"]]))
        else:
            unmatched.append((category, name))
    return matched, unmatched


def joaat(text):
    """The game's name hash (Jenkins one-at-a-time, lower-cased)."""
    h = 0
    for c in text.lower().encode():
        h = (h + c) & 0xFFFFFFFF
        h = (h + (h << 10)) & 0xFFFFFFFF
        h ^= h >> 6
    h = (h + (h << 3)) & 0xFFFFFFFF
    h ^= h >> 11
    return (h + (h << 15)) & 0xFFFFFFFF


# Race challenges: marker title -> the game's name (stat highestmedal.<name>). Dirt Track Trial checked in game;
# the names Save Garage lists by hash only were found by hashing (make_stat_probe.py).
RACE_CHALLENGES = {
    "Ambrosia Raceway - Raceway Trial": "ambrosiaambienttimetrial",
    "Gellhorn Raceway - Dragway Trial": "gellhornracewaydragstrip",
    "Gellhorn Raceway - Raceway Trial": "gellhornracewayambienttimetrial",
    "Hamlet - BMX Stunt Run": "hamletbackyardbmx",
    "Boone Speedway - Speedway Trial": "hamletambienttimetrial",
    "Mount Kalaga - Cycling Trial": "mountkalagadownhillmtb",
    "Thrillbilly Mud Club - Hill Climb Trial": "mudclubhillclimb",
    "Thrillbilly Mud Club - Swamp Run Trial": "mudclubswamprun",
    "Thrillbilly Mud Club - Drag Trial": "mudclubdragstrip",
    "Thrillbilly Mud Club - Oval Trial": "mudclubmudovalambienttimetrial",
    "Thrillbilly Mud Club - Air Time Stunt Run": "mudclubairtime",
    "Thrillbilly Mud Club - Dirt Track Trial": "mudclubmxambienttimetrial",
    "Waning Sands - Motocross Stunt Run": "waningsandsmx",
}
# Shooting ranges: marker title -> (the game's name, its courses). The two entrances and the free fire range have none.
_GRIFFIN_OPEN = ("beginner", "intermediate", "advanced")
_GRIFFIN_HOUSE = ("intermediate", "advanced", "master")
_RODGERS = ("beginner", "intermediate", "advanced", "master")
SHOOTING_RANGES = {
    "Griffin 3-Point Range": ("griffin3pointrange", _GRIFFIN_OPEN),
    "Griffin Hook Range": ("griffinhookrange", _GRIFFIN_OPEN),
    "Griffin Loop Range": ("griffinlooprange", _GRIFFIN_OPEN),
    "Griffin Maze Range": ("griffinmazerange", _GRIFFIN_HOUSE),
    "Griffin Compound Range": ("griffincompoundrange", _GRIFFIN_HOUSE),
    "Griffin Villa Range": ("griffinvillarange", _GRIFFIN_HOUSE),
    "Rodgers Ranch Saloon Range": ("rodgerssaloonrange", _RODGERS),
    "Rodgers Ranch Hunting Range": ("rodgershuntingrange", _RODGERS),
    "Rodgers Ranch Zombie Range": ("rodgersundeadrange", _RODGERS),
    "Rodgers Ranch Cops & Robbers Range": ("rodgerscopsandrobbersrange", _RODGERS),
    "Rodgers Ranch Market Range": ("rodgersmarketrange", _RODGERS),
    "Rodgers Ranch Alien Range": ("rodgersalienrange", _RODGERS),
}
# Venue written by the map in the drone markers -> the game's name, when removing the spaces is not enough
DRONE_VENUES = {"moreau": "moreausawmill"}


def activity_lines(mapgenie):
    """Drone routes (kind d: the marker's venue and race number are the game's venue and route a, b, c),
    race challenges (kind h) and shooting range courses (kind a, sets of one marker)."""
    categories = {c["id"]: c["name"] for g in mapgenie["groups"] for c in g["categories"]}
    drones, challenges, courses, sets = [], [], [], []
    for marker in mapgenie["markers"]:
        category, key = categories[marker["catId"]], "mg:%d" % marker["id"]
        if category == "Top Fun Drones":
            venue = re.search(r"^(?:\*\*)?Type:(?:\*\*)? (.+)$", marker["desc"], re.M).group(1)
            number = int(re.search(r"^(?:\*\*)?Race Number:(?:\*\*)? (\d+)$", marker["desc"], re.M).group(1))
            owner = norm(venue).replace(" ", "")
            owner = DRONE_VENUES.get(owner, owner)
            route = "route" + "abc"[number - 1]
            drones.append("%08X d %s %08X %08X" % (joaat(owner + "." + route), key, joaat(owner), joaat(route)))
        elif category == "Racing Challenge":
            challenges.append("%08X h %s" % (joaat(RACE_CHALLENGES[marker["title"]]), key))
        elif category == "Shooting Range" and marker["title"] in SHOOTING_RANGES:
            name, tiers = SHOOTING_RANGES[marker["title"]]
            courses += ["%08X a %s %08X %08X" % (joaat(name + "." + tier), name, joaat(name), joaat(tier)) for tier in tiers]
            sets.append("= %s %s" % (name, key))
    return drones + challenges + courses + sets


# Race circuits: map category -> the game's group (stat uniqueraceswon.<group>, different races won there).
RACE_CIRCUITS = {
    "Hit 'n' Run VC": "vcgroup",
    "Thrillbilly Mud Club": "thrillbillymudclubgroup",
    "Gellhorn Raceway": "gellhornracewaygroup",
    "Hamlet Boone Speedway": "hamletboonespeedwaygroup",
    "Ambrosia Raceway": "ambrosiagroup",
    "Animal Crackers": "lcgroup",
}
SAFE_MAX_DIST = 120.0  # the farthest safe is 105 m from the marker of its operation


def circuit_lines(mapgenie):
    """Race circuits (kind v): the game's group, how many races it has, and their markers (a set). The game
    does not tell which race is which marker, so a circuit is ticked once all its races are won."""
    categories = {c["id"]: c["name"] for g in mapgenie["groups"] for c in g["categories"]}
    out = []
    for category, group in RACE_CIRCUITS.items():
        keys = ["mg:%d" % m["id"] for m in mapgenie["markers"] if categories[m["catId"]] == category]
        out.append("%08X v %s %d" % (joaat(group), group, len(keys)))
        out += ["= %s %s" % (group, key) for key in keys]
    return out


def safe_lines(mapgenie):
    """"+ <operation> <safe>": the map's safes are key valuables of illegal operations, and the game only calls
    an operation cleared once its key valuables are looted. Each safe goes with the nearest operation."""
    categories = {c["id"]: (g["name"], c["name"]) for g in mapgenie["groups"] for c in g["categories"]}
    operations = [m for m in mapgenie["markers"] if categories[m["catId"]][0] == "Illegal Operations"]
    out = []
    for safe in mapgenie["markers"]:
        if categories[safe["catId"]][1] != "Safe":
            continue
        dist = lambda m: math.hypot(m["wx"] - safe["wx"], m["wy"] - safe["wy"])  # noqa: E731
        nearest = min(operations, key=dist)
        if dist(nearest) <= SAFE_MAX_DIST:
            out.append("+ mg:%d mg:%d" % (nearest["id"], safe["id"]))
    return out


def atm_lines(mapgenie):
    """Towable ATMs (kind x): the game counts the towed ones (robbed.atmrobberylocations, checked in game) without
    saying where, so the mod ticks the one the player was at. The ordinary ATMs of the map are services."""
    categories = {c["id"]: c["name"] for g in mapgenie["groups"] for c in g["categories"]}
    return ["%08X x atm_tow" % joaat("atmrobberylocations")] + [
        "@ atm_tow mg:%d" % m["id"] for m in mapgenie["markers"] if categories[m["catId"]] == "ATM (Towable)"]


def lab_lines(mapgenie):
    """Labs (kind y): finishing one raises the count of optional tasks, the only statistic seen to move in game;
    the mod ticks the lab when the player is right there."""
    categories = {c["id"]: c["name"] for g in mapgenie["groups"] for c in g["categories"]}
    return ["%08X y lab" % joaat("sidetaskscompleted")] + [
        "@ lab mg:%d" % m["id"] for m in mapgenie["markers"] if categories[m["catId"]] == "Kitty Litter Lab"]


def load_item_table(path, reading=None):
    """data/game_items.txt -> ({hash: (kind, key or set/pool name)}, {set: [keys]}, {set: [member hashes]})."""
    from pathlib import Path
    items, sets, set_members = {}, collections.defaultdict(list), collections.defaultdict(list)
    for line in Path(path).read_text(encoding="ascii").splitlines():
        parts = line.split()
        if len(parts) != 3 or parts[0].startswith("#"):
            continue
        if parts[0] == "=":
            sets[parts[1]].append(parts[2])
        elif parts[0] == "&":
            if reading is not None:
                reading.setdefault(parts[1], []).append(parts[2])
        elif parts[0] not in ("@", "+"):
            items[int(parts[0], 16)] = (parts[1], parts[2])
            if parts[1] == "s":
                set_members[parts[2]].append(int(parts[0], 16))
    return items, sets, set_members
