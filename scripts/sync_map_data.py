#!/usr/bin/env python3
"""
Syncs the MapGenie data and icon atlas for BlipMap.
Fetches the yellow box positions from Gamersky.

Usage:
    python sync_map_data.py [--out <dir>]
"""
import argparse
import html
import io
import json
import math
import re
import urllib.request
from pathlib import Path
from PIL import Image

from add_yellow_boxes import CATEGORY_ID, add_yellow_boxes
from build_safe_codes import DATA as SHIPPED_DATA, apply_to_mapgenie, load_intros

UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"

# Calibrated from 99 inlier landmarks across Leonida (median residual < 9m across 15km span).
# Maps the game world (wx, wy) <-> Web Mercator tile-local (tx, ty) inside z=8 tile (127, 127).
DEFAULT_CAL = {
    "ax": 3.0496009474e-05,
    "bx": 0.61589673,
    "ay": -3.0489054678e-05,
    "by": 0.52436612,
}

GROUP_COLORS = [
    "ff5e7e", "ffaa3b", "38d9a9", "4dabf7", "c070ff",
    "ffd43b", "ff6b6b", "69db7c", "74c0fc", "f783ac",
    "a9e34b", "66d9e8", "ffa94d", "b197fc", "20c997", "ff8787"
]


def http_get(url: str, referer: str | None = None, timeout: int = 25) -> bytes:
    headers = {"User-Agent": UA}
    if referer:
        headers["Referer"] = referer
    req = urllib.request.Request(url, headers=headers)
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return r.read()


def http_post_json(url: str, payload: dict, referer: str, origin: str, timeout: int = 25) -> dict:
    data = json.dumps(payload).encode("utf-8")
    req = urllib.request.Request(
        url,
        data=data,
        headers={
            "User-Agent": UA,
            "Content-Type": "application/json",
            "Referer": referer,
            "Origin": origin,
        },
    )
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read().decode("utf-8", "replace"))


def strip_html(text: str | None) -> str:
    if not text:
        return ""
    s = re.sub(r"<br\s*/?>", "\n", text, flags=re.I)
    s = re.sub(r"</p\s*>", "\n", s, flags=re.I)
    s = re.sub(r"<[^>]+>", "", s)
    s = html.unescape(s)
    # Collapse excessive whitespace & newlines
    lines = [re.sub(r"[ \t]+", " ", ln).strip() for ln in s.splitlines()]
    lines = [ln for ln in lines if ln]
    return "\n".join(lines)[:900]


def lnglat_to_tile01(lng: float, lat: float) -> tuple[float, float]:
    """Convert Web Mercator (lng, lat) to normalized [0, 1] inside z=8 tile (127, 127)."""
    mx = (lng + 180.0) / 360.0
    lat_rad = math.radians(max(-85.0511, min(85.0511, lat)))
    my = (1.0 - math.log(math.tan(lat_rad) + 1.0 / math.cos(lat_rad)) / math.pi) / 2.0
    return mx * 256.0 - 127.0, my * 256.0 - 127.0


def tile01_to_world(tx: float, ty: float, cal: dict) -> tuple[float, float]:
    wx = (tx - cal["bx"]) / cal["ax"]
    wy = (ty - cal["by"]) / cal["ay"]
    return round(wx, 2), round(wy, 2)


def fetch_yellow_box_positions(cal: dict) -> list[dict]:
    print("[1/2] Fetching yellow box positions from Gamersky...")
    ref = "https://www.gamersky.com/tools/map/gta6/"
    orig = "https://www.gamersky.com"
    lm_res = http_post_json(
        "https://mapapi.gamersky.com/landmark/getLandmarkList",
        {
            "gameMapId": 261,
            "keyword": None,
            "catalogIdsSelected": [CATEGORY_ID],
            "userLabelTypeName": None,
            "userId": "",
            "isConditionNoneEnable": False,
        },
        ref,
        orig,
        timeout=30,
    )
    raw_lms = lm_res.get("landmarks") or []
    markers_out = []
    for p in raw_lms:
        x_val = p.get("x")
        y_val = p.get("y")
        if x_val is None or y_val is None:
            continue
        lng = float(x_val)
        lat = float(y_val)
        tx, ty = lnglat_to_tile01(lng, lat)
        wx, wy = tile01_to_world(tx, ty, cal)
        cid = int(p.get("landmarkCatalogId") or 0)
        if cid != CATEGORY_ID:
            continue
        markers_out.append({
            "id": int(p["id"]),
            "catId": cid,
            "tx": round(tx, 7),
            "ty": round(ty, 7),
            "wx": wx,
            "wy": wy,
        })
    if not markers_out:
        raise ValueError("No yellow box positions in the Gamersky response")
    return markers_out


def sync_mapgenie(out_dir: Path, cal: dict) -> dict:
    print("[2/2] Fetching MapGenie Leonida mapData, atlas & locations (mapId=1100)...")
    page_url = "https://mapgenie.io/grand-theft-auto-6/maps/leonida"
    page_html = http_get(page_url).decode("utf-8", "replace")
    idx = page_html.find("window.mapData = {")
    if idx < 0:
        raise RuntimeError("Could not find window.mapData in MapGenie page")
    md, _ = json.JSONDecoder().raw_decode(page_html[idx + len("window.mapData = "):])

    # Extract atlas URL dynamically from page HTML
    m_atlas = re.search(r"(https://media\.mapgenie\.io/v2/assets/prod/games/grand-theft-auto-6/icon-set/build/[^\"'\s<]+/atlas)", page_html)
    atlas_base = m_atlas.group(1) if m_atlas else "https://media.mapgenie.io/v2/assets/prod/games/grand-theft-auto-6/icon-set/build/v233/atlas"
    atlas_json = json.loads(http_get(atlas_base + ".json").decode("utf-8", "replace"))
    atlas_png = http_get(atlas_base + ".png")
    (out_dir / "icons").mkdir(parents=True, exist_ok=True)
    (out_dir / "icons" / "mapgenie_atlas.png").write_bytes(atlas_png)

    def resolve_atlas_rect(icon_name: str) -> list[int]:
        if not icon_name:
            return [0, 0, 0, 0]
        for cand in (icon_name, f"g.{icon_name}.a", f"g.{icon_name}", f"g.{icon_name}.ffffff"):
            if cand in atlas_json:
                r = atlas_json[cand]
                return [int(r["x"]), int(r["y"]), int(r["width"]), int(r["height"])]
        for k, r in atlas_json.items():
            if k.startswith(f"g.{icon_name}.") or k.endswith(f".{icon_name}"):
                return [int(r["x"]), int(r["y"]), int(r["width"]), int(r["height"])]
        return [0, 0, 0, 0]

    groups_out = []
    for gi, g in enumerate(md.get("groups") or []):
        g_color = (g.get("color") or GROUP_COLORS[gi % len(GROUP_COLORS)]).lstrip("#")
        cats_out = []
        for c in g.get("categories") or []:
            cid = int(c["id"])
            c_color = (c.get("color") or g_color).lstrip("#")
            cats_out.append({
                "id": cid,
                "name": (c.get("title") or f"Cat {cid}").strip(),
                "color": c_color,
                "iconRect": resolve_atlas_rect(c.get("icon") or ""),
            })
        groups_out.append({
            "id": int(g["id"]),
            "name": (g.get("title") or f"Group {gi+1}").strip(),
            "color": g_color,
            "categories": cats_out,
        })

    api_data = json.loads(
        http_get("https://mapgenie.io/api/v1/maps/1100/data", referer=page_url).decode("utf-8", "replace")
    )

    regions_out = []
    for r in api_data.get("regions") or []:
        cx, cy = r.get("center_x"), r.get("center_y")
        if cx is None or cy is None:
            continue
        tx, ty = lnglat_to_tile01(float(cx), float(cy))
        wx, wy = tile01_to_world(tx, ty, cal)
        regions_out.append({
            "name": (r.get("title") or "").strip(),
            "tx": round(tx, 7),
            "ty": round(ty, 7),
            "wx": wx,
            "wy": wy,
        })

    markers_out = []
    for l in api_data.get("locations") or []:
        lat_s, lng_s = l.get("latitude"), l.get("longitude")
        if lat_s is None or lng_s is None:
            continue
        tx, ty = lnglat_to_tile01(float(lng_s), float(lat_s))
        wx, wy = tile01_to_world(tx, ty, cal)
        markers_out.append({
            "id": int(l["id"]),
            "catId": int(l["category_id"]),
            "title": (l.get("title") or "").strip(),
            "desc": strip_html(l.get("description")),
            "tx": round(tx, 7),
            "ty": round(ty, 7),
            "wx": wx,
            "wy": wy,
        })

    out = {
        "source": "mapgenie",
        "groups": groups_out,
        "regions": regions_out,
        "markers": markers_out,
    }
    apply_to_mapgenie(out, load_intros(SHIPPED_DATA / "safe_codes.txt"))
    style_standout_vehicles(out)
    (out_dir / "data").mkdir(parents=True, exist_ok=True)
    with open(out_dir / "data" / "mapgenie.json", "w", encoding="utf-8") as f:
        json.dump(out, f, ensure_ascii=False, separators=(",", ":"))
    print(f"      MapGenie saved: {len(groups_out)} groups, {len(markers_out)} markers, {len(regions_out)} regions.")
    return out


def style_standout_vehicles(mapgenie):
    group = next((group for group in mapgenie["groups"] if group["name"] == "Standout Vehicles"), None)
    if group is None or not group["categories"]:
        return
    categories = group["categories"]
    if any(category["id"] == 30296 for category in categories):
        return
    if any(category["id"] == 30296 for group in mapgenie["groups"] for category in group["categories"]):
        raise ValueError("Key Valuable Vehicle category ID is already in use")
    blue = next(category for group in mapgenie["groups"] for category in group["categories"]
                if category["name"] == "Randy Vehicle")
    gold = categories[0]["iconRect"]
    standout_ids = {category["id"] for category in categories}
    for marker in mapgenie["markers"]:
        if marker["catId"] in standout_ids and re.search(r"\bkey valuable\b", marker["desc"], re.I):
            marker["catId"] = 30296
    for category in categories:
        category["iconRect"] = blue["iconRect"]
        category["color"] = blue["color"]
    categories.append({"id": 30296, "name": "Key Valuable Vehicle", "color": "ffd43b", "iconRect": gold})


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(Path(__file__).resolve().parent.parent / "assets"),
                    help="asset directory, or the installed BlipMap directory")
    args = ap.parse_args()

    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)

    cal = dict(DEFAULT_CAL)
    boxes = fetch_yellow_box_positions(cal)
    sync_mapgenie(out_dir, cal)
    add_yellow_boxes(out_dir / "data", boxes)
    print("All BlipMap assets synced successfully!")


if __name__ == "__main__":
    main()
