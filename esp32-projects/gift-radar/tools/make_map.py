#!/usr/bin/env python3
"""
Mom's Radar · tools/make_map.py: the data for the "Where's Gary?" map.

Reads Natural Earth GeoJSON files (public domain, naturalearthdata.com) and
writes main/map_data.c, for North America only (where Gary flies, BOX):
  - coastlines, lakes, rivers and country borders at 1:10m, as lines;
  - US states and Canadian provinces at 1:10m, as outlines (filled as the
    land, drawn as the state lines, and used to say which state Gary is
    over), with their two-letter codes and label points;
  - towns and cities of 20,000 people or more (1:10m populated places).
Each line is thinned (Douglas-Peucker): finely (FINE, about 200 m) inside
DETAIL, the lower 48 (where Gary flies, and any US state seen close up), and
coarsely (COARSE, about 2 km) elsewhere. Points are stored as
ten-thousandths of a degree (about 11 m) in int32 pairs; each line keeps
its bounding box (hundredths) so the board can skip what is off the map.

Download the six files from
  https://github.com/nvkelso/natural-earth-vector/tree/master/geojson
into one folder, then:
  python3 tools/make_map.py <that folder> > main/map_data.c
"""
import json
import math
import os
import sys
import unicodedata

COAST, LAKE, BORDER, STATE, RIVER = 0, 1, 2, 3, 5     # 4 was the world inset (gone)
SOURCES = [   # file, kind, the biggest Natural Earth scalerank kept
    ("ne_10m_coastline.geojson", COAST, 99),
    ("ne_10m_lakes.geojson", LAKE, 99),
    ("ne_10m_admin_0_boundary_lines_land.geojson", BORDER, 99),
    ("ne_10m_rivers_lake_centerlines.geojson", RIVER, 7),
]
STATES = "ne_10m_admin_1_states_provinces.geojson"
DETAIL = (24.0, -125.0, 50.0, -66.0)              # lat min, lon min, lat max, lon max: the lower 48, in detail
FINE, COARSE = 0.002, 0.02                        # thinning tolerance, degrees (~200 m, ~2 km)
LAKE_MIN = (0.03, 0.3)                            # smallest lake kept (box diagonal, degrees): in DETAIL, elsewhere
SCALE = 10000                                     # points: ten-thousandths of a degree
PLACES = "ne_10m_populated_places_simple.geojson"
COUNTRIES = {"US", "CA"}                          # states and provinces
BOX = (15.0, -170.0, 75.0, -50.0)                 # lat min, lon min, lat max, lon max: North America
CITY_MIN = 20000                                  # people


def perp(p, a, b):
    (x, y), (x1, y1), (x2, y2) = p, a, b
    dx, dy = x2 - x1, y2 - y1
    if dx == 0 and dy == 0:
        return math.hypot(x - x1, y - y1)
    t = max(0.0, min(1.0, ((x - x1) * dx + (y - y1) * dy) / (dx * dx + dy * dy)))
    return math.hypot(x - (x1 + t * dx), y - (y1 + t * dy))


def in_detail(p):
    lon, lat = p
    return DETAIL[0] <= lat <= DETAIL[2] and DETAIL[1] <= lon <= DETAIL[3]


def thin(pts, tol=None):
    """Douglas-Peucker, without recursion (long coastlines). The tolerance
    is FINE where the point in question is inside DETAIL, else COARSE."""
    if len(pts) < 3:
        return pts
    keep = [False] * len(pts)
    keep[0] = keep[-1] = True
    stack = [(0, len(pts) - 1)]
    while stack:
        i, j = stack.pop()
        best, k = 0.0, -1
        for m in range(i + 1, j):
            d = perp(pts[m], pts[i], pts[j])
            if d > best:
                best, k = d, m
        if k >= 0 and best > (FINE if in_detail(pts[k]) else COARSE):
            keep[k] = True
            stack += [(i, k), (k, j)]
    return [p for p, kp in zip(pts, keep) if kp]


def lines_of(geom):
    t, c = geom["type"], geom["coordinates"]
    if t == "LineString":
        return [c]
    if t == "MultiLineString":
        return c
    if t == "Polygon":
        return c[:1]                              # the outer ring only (no lakes inside a state)
    if t == "MultiPolygon":
        return [poly[0] for poly in c]
    return []


def ascii(text):
    """The screen's font is plain ASCII: Quebec, not Qu\u00e9bec."""
    return unicodedata.normalize("NFKD", text).encode("ascii", "ignore").decode().replace('"', "")


def in_box(lats, lons):
    return min(lats) <= BOX[2] and max(lats) >= BOX[0] and min(lons) <= BOX[3] and max(lons) >= BOX[1]


def load(folder, name):
    with open(os.path.join(folder, name), encoding="utf-8") as f:
        return json.load(f)["features"]


def add_line(pts, lines, line, kind, clip=True):
    if clip and not in_box([p[1] for p in line], [p[0] for p in line]):
        return False                              # off the map: don't even thin it
    q = []
    for lon, lat, *_ in thin([(p[0], p[1]) for p in line]):
        pt = (int(round(lat * SCALE)), int(round(lon * SCALE)))
        if not q or q[-1] != pt:
            q.append(pt)
    if len(q) < 2:
        return False
    lats = [p[0] / SCALE for p in q]
    lons = [p[1] / SCALE for p in q]
    lines.append((len(pts), len(q), kind, math.floor(min(lats) * 100), math.floor(min(lons) * 100),
                  math.ceil(max(lats) * 100), math.ceil(max(lons) * 100)))
    pts += q
    return True


def big_enough(line):
    """Lakes: only those big enough to see (a smaller limit in DETAIL)."""
    lons = [p[0] for p in line]
    lats = [p[1] for p in line]
    diag = math.hypot(max(lats) - min(lats), max(lons) - min(lons))
    return diag >= (LAKE_MIN[0] if in_detail((sum(lons) / len(lons), sum(lats) / len(lats))) else LAKE_MIN[1])


def main(folder):
    pts, lines = [], []
    # States and provinces first: their outlines are the state lines.
    regions = []
    for feat in load(folder, STATES):
        p = feat["properties"]
        if p.get("iso_a2") not in COUNTRIES:
            continue
        first = len(lines)
        for ring in lines_of(feat["geometry"]):
            add_line(pts, lines, ring, STATE, clip=False)
        if len(lines) == first:
            continue
        box = [min(lines[k][3] for k in range(first, len(lines))), min(lines[k][4] for k in range(first, len(lines))),
               max(lines[k][5] for k in range(first, len(lines))), max(lines[k][6] for k in range(first, len(lines)))]
        regions.append((ascii(p["name"]), p["postal"], int(round(p["latitude"] * 100)), int(round(p["longitude"] * 100)),
                        first, len(lines) - first, *box))
    for name, kind, rank in SOURCES:
        for feat in load(folder, name):
            if (feat["properties"].get("scalerank") or 0) > rank:
                continue
            for line in lines_of(feat["geometry"] or {"type": "", "coordinates": []}):
                if kind == LAKE and not big_enough(line):
                    continue
                add_line(pts, lines, line, kind)
    cities = []
    for feat in load(folder, PLACES):
        p = feat["properties"]
        lat, lon = p["latitude"], p["longitude"]
        if p["pop_max"] < CITY_MIN or not (BOX[0] <= lat <= BOX[2] and BOX[1] <= lon <= BOX[3]):
            continue
        cities.append((int(round(lat * 100)), int(round(lon * 100)), int(p["pop_max"]), ascii(p["nameascii"] or p["name"])[:23]))
    cities.sort(key=lambda c: -c[2])                # biggest first: they get their label first
    out = sys.stdout
    out.write("/* Generated by tools/make_map.py from Natural Earth (public domain). Do not edit. */\n")
    out.write('#include "map_data.h"\n\n')
    out.write("const map_pt_t MAP_PTS[%d] = {\n" % len(pts))
    for i in range(0, len(pts), 8):
        out.write("    " + " ".join("{%d,%d}," % p for p in pts[i:i + 8]) + "\n")
    out.write("};\n\nconst map_line_t MAP_LINES[%d] = {\n" % len(lines))
    for l in lines:
        out.write("    {%d,%d,%d,{%d,%d,%d,%d}},\n" % l)
    out.write("};\n\nconst size_t MAP_LINE_COUNT = %d;\n" % len(lines))
    out.write("\n/* name, code, label point, its outlines in MAP_LINES (first, how many), box */\n")
    out.write("const map_region_t MAP_REGIONS[%d] = {\n" % len(regions))
    for r in regions:
        out.write('    {"%s","%s",%d,%d,%d,%d,{%d,%d,%d,%d}},\n' % r)
    out.write("};\n\nconst size_t MAP_REGION_COUNT = %d;\n" % len(regions))
    out.write("\n/* lat, lon, people, name: biggest first */\n")
    out.write("const map_city_t MAP_CITIES[%d] = {\n" % len(cities))
    for c in cities:
        out.write('    {%d,%d,%d,"%s"},\n' % c)
    out.write("};\n\nconst size_t MAP_CITY_COUNT = %d;\n" % len(cities))
    sys.stderr.write("%d lines, %d points, %d regions, %d cities (%d KB)\n" % (
        len(lines), len(pts), len(regions), len(cities), (len(pts) * 8 + len(lines) * 16 + len(regions) * 24 + len(cities) * 32) // 1024))


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(sys.argv[1])
