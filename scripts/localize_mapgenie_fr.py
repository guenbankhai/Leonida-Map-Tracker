"""Writes markers.fr.json, the French texts of a MapGenie dataset, using a local Argos model.

    python scripts/localize_mapgenie_fr.py assets/data/mapgenie.json assets/data/markers.fr.json <model>
"""

import argparse
import json
import re
from pathlib import Path

from split_marker_texts import extract_french, write_markers_file

import ctranslate2
import sentencepiece


LABELS = {
    "Points of Interest": "Points d’intérêt", "Robberies": "Braquages", "Vehicles": "Véhicules",
    "Style": "Style", "Food & Drink": "Restauration", "Standout Vehicles": "Véhicules remarquables",
    "Exploration": "Exploration", "Kenton's Treasures": "Trésors de Kenton",
    "Collectible Cards": "Cartes à collectionner", "WAiNK Locations": "Lieux WAiNK",
    "AHOL Street Art - Geographies of Trash": "Art urbain AHOL – Géographie des déchets",
    "Sports": "Sports", "Activities": "Activités", "Stunts": "Cascades", "Racing": "Courses",
    "Illegal Operations": "Activités illégales", "ATM": "Distributeur de billets", "Gym": "Salle de sport",
    "Club": "Boîte de nuit", "Bank": "Banque", "Big Bank": "Grande banque", "Payday Loans": "Prêts sur salaire",
    "Low-End Jewelry Store": "Bijouterie bon marché", "High-End Jewelry Store": "Bijouterie de luxe",
    "Pawn Shop": "Prêteur sur gage", "ATM (Towable)": "Distributeur remorquable",
    "Convenience Store": "Supérette", "Fast Food": "Restauration rapide", "Liquor Store": "Magasin d’alcool",
    "Contact": "Contact", "Safe": "Coffre-fort", "Kitty Litter Lab": "Laboratoire Kitty Litter",
    "Mod Shop": "Atelier de tuning", "Gas Station": "Station-service", "Car Wash": "Station de lavage",
    "Electric Charger": "Borne de recharge", "Bus Stop": "Arrêt de bus", "Train Station": "Gare",
    "Ferry Terminal": "Gare maritime", "Rental Vehicle": "Véhicule de location",
    "Purchasable Garage": "Garage à vendre", "Garage": "Garage", "Rare Vehicle": "Véhicule rare",
    "Randy Vehicle": "Véhicule de Randy", "Moses Vehicle": "Véhicule de Moses",
    "Casual & Street": "Tenues décontractées et streetwear", "Sportswear": "Vêtements de sport",
    "Formal": "Tenues habillées", "Souvenir & Swimwear": "Souvenirs et maillots de bain",
    "Thrift": "Friperie", "Footwear": "Chaussures", "Hair & Beauty": "Coiffure et beauté",
    "Tattoos": "Tatouages", "Electronics": "Électronique", "Unique Clothing": "Vêtements uniques",
    "Jason's Magazine Style": "Tenue de magazine de Jason", "Lucia's Magazine Style": "Tenue de magazine de Lucia",
    "Magazine Tattoo": "Tatouage de magazine", "Watch": "Montre", "Cafes & Takeout": "Cafés et vente à emporter",
    "Bar": "Bar", "Street Food": "Cuisine de rue", "Ultra-Luxe": "Grand luxe",
    "Street Racer": "Voiture de course de rue", "Stock Car": "Stock-car", "Race Bikes": "Motos de course",
    "Demolition Derby": "Derby de démolition", "Mudder": "Véhicule pour la boue", "Ripped & Shredded": "Cabossés",
    "Retro": "Rétro", "All-Terrain": "Tout-terrain", "Blinged Up": "Bling-bling", "Girly Pop": "Girly pop",
    "Patriot": "Patriote", "Swamp Style": "Style des marais", "Fine Art": "Beaux-arts",
    "Law & Order": "Forces de l’ordre", "Clout Chaser": "En quête de gloire", "Pedal Power": "À pédales",
    "Throwback": "À l’ancienne", "Underwater Discoveries": "Découvertes sous-marines",
    "Meteorite": "Météorite", "Book Swap": "Boîte à livres", "Unique Weapon Variant": "Variante d’arme unique",
    "Cocaine Flamingo": "Flamant à la cocaïne", "Magazine, Book, or Comic": "Magazine, livre ou BD",
    "Unique Playlist": "Playlist unique", "1010 Mural": "Fresque 1010", "Gold Doubloon": "Doublon d’or",
    "Shipwreck": "Épave", "Kenton's Treasure": "Trésor de Kenton", "Landmark": "Lieu emblématique",
    "Curiosity": "Curiosité", "Sculpture": "Sculpture", "Peewee Billboard": "Panneau Peewee",
    "NoFlusher Tag": "Tag NoFlusher", "Armchair": "Fauteuil", "Bucket": "Seau", "Chair": "Chaise",
    "Cone": "Cône", "Container": "Conteneur", "Fridge": "Réfrigérateur", "Mattress": "Matelas",
    "Pallet": "Palette", "Tire": "Pneu", "TV": "Téléviseur", "Wheel": "Roue",
    "Basketball Hoop": "Panier de basket", "Golf Course": "Terrain de golf", "Mini-Golf Course": "Minigolf",
    "Pool Table": "Table de billard", "Meditation Spot": "Lieu de méditation",
    "Shooting Range": "Stand de tir", "Arcade Machine": "Borne d’arcade", "Fishing Hotspot": "Coin de pêche",
    "Stunt Jump": "Saut acrobatique", "Base Jump": "Base jump", "Knife Flight": "Vol sur la tranche",
    "Under the Bridge": "Passage sous un pont", "Racing Introduction": "Introduction aux courses",
    "Racing Challenge": "Défi de course", "Criminals": "Criminels",
}

HEADINGS = {
    "location": "Emplacement", "security": "Sécurité", "type": "Type", "route": "Itinéraire",
    "access": "Accès", "tracker": "Traceur", "era": "Époque", "body condition": "État de la carrosserie",
    "seats": "Places", "specialist": "Spécialiste", "storage": "Capacité du coffre", "sell value": "Prix de revente",
    "collection": "Collection", "cost to register": "Frais d’immatriculation", "features": "Caractéristiques",
    "take value": "Valeur du butin", "challenge": "Défi", "style": "Style", "race number": "Numéro de course",
    "par time": "Temps de référence", "reward": "Récompense", "buy in": "Frais d’inscription",
    "payout": "Gain", "laps": "Tours", "racers": "Participants", "key valuables": "Butin principal",
    "rating": "Évaluation", "rental car": "Voiture de location", "price": "Prix", "inventory": "Inventaire",
}

COLORS = {
    "Black": "Noir", "Blue": "Bleu", "Bronze": "Bronze", "Brown": "Marron", "Gold": "Or", "Green": "Vert",
    "Grey": "Gris", "Gray": "Gris", "Orange": "Orange", "Pink": "Rose", "Purple": "Violet",
    "Red": "Rouge", "Silver": "Argent", "Teal": "Bleu sarcelle", "White": "Blanc", "Yellow": "Jaune",
    "Standard": "Standard", "Deep Red": "Rouge foncé", "Navy Blue": "Bleu marine",
    "Light Blue": "Bleu clair", "Maroon": "Bordeaux", "Dusty Pink": "Rose poudré",
    "Bright Orange": "Orange vif",
}

NUMBERED_TITLES = LABELS | {
    "Armchairs": "Fauteuil", "Buckets": "Seau", "Chairs": "Chaise", "Cones": "Cône",
    "Containers": "Conteneur", "Fridges": "Réfrigérateur", "Mattresses": "Matelas",
    "Pallets": "Palette", "Tires": "Pneu", "TVs": "Téléviseur", "Wheels": "Roue",
    "Electric Charger": "Borne de recharge", "Hoop": "Panier de basket",
    "Hotspot": "Coin de pêche", "Tattoo": "Tatouage",
}

TERMS = {
    "None": "Aucun", "Unconfirmed": "À confirmer", "High": "Élevée", "Medium": "Moyenne",
    "Low": "Faible", "Locked": "Verrouillé", "Unlocked": "Déverrouillé", "Alarmed": "Sous alarme",
    "On top of a black chair against the wall of the central terminal inside VCIA":
        "Sur une chaise noire adossée au mur du terminal central de l’aéroport international de Vice City (VCIA).",
}

MARKDOWN_LINK = re.compile(r"\[([^\]\n]+)\]\(https?://[^)\s]+\)")
PLAIN_HEADING = re.compile(r"^([^:\n]+):[ \t]*")
HEADING = re.compile(r"^\*\*([^*\n:]+:?)\*\*\s*:?\s*")
ROUTE = re.compile(r"^(\d+)\s*-\s*(.+?)\s+to\s+(.+)$")


def description_lines(text):
    for line in text.splitlines():
        line = MARKDOWN_LINK.sub(r"\1", line.strip())
        bullet = "- " if line.startswith("- ") else ""
        if bullet:
            line = line[2:]
        match = HEADING.match(line)
        if not match:
            plain = PLAIN_HEADING.match(line)
            if plain and plain[1].lower() in HEADINGS:
                match = plain
        heading = match[1].rstrip(":") if match else ""
        body = line[match.end():] if match else line
        yield bullet, heading, body.replace("**", "").strip()


def title_in_french(title, is_card):
    left, sep, suffix = title.rpartition(" - ")
    if is_card and sep and suffix in COLORS:
        return f"{left} – {COLORS[suffix]}"
    if title in LABELS:
        return LABELS[title]
    for label, translation in NUMBERED_TITLES.items():
        if title.startswith(label) and re.match(r" \d", title[len(label):]):
            return translation + title[len(label):]
    return title


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path, help="markers.fr.json to write")
    parser.add_argument("model", type=Path, help="Extracted Argos English-to-French package")
    args = parser.parse_args()
    data = json.loads(args.source.read_text(encoding="utf-8-sig"))
    card_categories = {
        category["id"] for group in data["groups"] if group["name"] == "Collectible Cards"
        for category in group["categories"]
    }
    descriptions = {m["desc"]: list(description_lines(m["desc"])) for m in data["markers"] if m["desc"].strip()}
    inputs = set()
    for lines in descriptions.values():
        route = bool(lines and lines[0][1].lower() == "route")
        for _, heading, body in lines:
            if heading and heading.lower() not in HEADINGS:
                inputs.add(heading)
            if not route and body and any(c.isalpha() for c in body) and body not in TERMS:
                inputs.add(body)

    engine = ctranslate2.Translator(str(args.model / "model"), compute_type="int8", inter_threads=2, intra_threads=4)
    tokenizer = sentencepiece.SentencePieceProcessor(model_file=str(args.model / "sentencepiece.model"))
    candidates = sorted(inputs, key=lambda text: (len(text), text))
    translations = dict(TERMS)
    for start in range(0, len(candidates), 192):
        batch = candidates[start:start + 192]
        encoded = tokenizer.encode(batch, out_type=str)
        results = engine.translate_batch(encoded, beam_size=3, max_batch_size=32, replace_unknowns=True,
                                         max_decoding_length=min(640, max(map(len, encoded)) * 3 + 16))
        for original, result in zip(batch, results, strict=True):
            translated = tokenizer.decode(result.hypotheses[0]).replace("▁", " ")
            translated = re.sub(r"[ \t]+", " ", translated).strip()
            translations[original] = translated if translated and "<unk>" not in translated else original
        print(f"{start + len(batch)}/{len(candidates)} text segments", flush=True)

    for group in data["groups"]:
        if group["name"] in LABELS:
            group["nameFr"] = LABELS[group["name"]]
        for category in group["categories"]:
            if category["name"] in LABELS:
                category["nameFr"] = LABELS[category["name"]]
    for marker in data["markers"]:
        title = title_in_french(marker["title"], marker["catId"] in card_categories)
        if title != marker["title"]:
            marker["titleFr"] = title
        if marker["desc"] in descriptions:
            lines_fr = []
            lines = descriptions[marker["desc"]]
            route = bool(lines and lines[0][1].lower() == "route")
            for bullet, heading, body in lines:
                label = HEADINGS.get(heading.lower(), translations.get(heading, heading))
                if route:
                    match = ROUTE.fullmatch(body)
                    text_fr = f"{match[1]} – De {match[2]} à {match[3]}" if match else body
                else:
                    text_fr = translations.get(body, body)
                lines_fr.append(bullet + (f"{label} :" if label else "") + (" " if label and text_fr else "") + text_fr)
            marker["descFr"] = "\n".join(lines_fr).strip()
    write_markers_file(args.output, "fr", *extract_french(data))


if __name__ == "__main__":
    main()
