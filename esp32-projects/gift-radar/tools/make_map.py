#!/usr/bin/env python3
"""
Gift Radar · tools/make_map.py: the data for the "Where's Gary?" map.

Reads Natural Earth GeoJSON files (public domain, naturalearthdata.com) and
writes main/map_data.c, for North America only (where Gary flies, BOX):
  - coastlines, lakes, rivers and country borders at 1:50m, as lines;
  - US states and Canadian provinces at 1:50m, as outlines (drawn as the
    state lines, and used to say which state Gary is over), with their
    two-letter codes and label points;
  - towns and cities of 20,000 people or more (1:10m populated places).
Each line is thinned (Douglas-Peucker) and stored as hundredths of a
degree in int16 pairs, with its bounding box so the board can skip what is
off the map.

Download the seven files from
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
SOURCES = [   # file, kind, thinning tolerance (degrees)
    ("ne_50m_coastline.geojson", COAST, 0.02),
    ("ne_50m_lakes.geojson", LAKE, 0.02),
    ("ne_50m_admin_0_boundary_lines_land.geojson", BORDER, 0.02),
    ("ne_50m_rivers_lake_centerlines.geojson", RIVER, 0.02),
]
STATES = "ne_50m_admin_1_states_provinces.geojson"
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


def thin(pts, tol):
    """Douglas-Peucker, without recursion (long coastlines)."""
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
        if k >= 0 and best > tol:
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


def add_line(pts, lines, line, kind, tol, clip=True):
    q = []
    for lon, lat, *_ in thin([(p[0], p[1]) for p in line], tol):
        pt = (int(round(lat * 100)), int(round(lon * 100)))
        if not q or q[-1] != pt:
            q.append(pt)
    if len(q) < 2:
        return False
    lats = [p[0] / 100 for p in q]
    lons = [p[1] / 100 for p in q]
    if clip and not in_box(lats, lons):
        return False
    lines.append((len(pts), len(q), kind, int(min(lats) * 100), int(min(lons) * 100), int(max(lats) * 100), int(max(lons) * 100)))
    pts += q
    return True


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
            add_line(pts, lines, ring, STATE, 0.02, clip=False)
        if len(lines) == first:
            continue
        box = [min(lines[k][3] for k in range(first, len(lines))), min(lines[k][4] for k in range(first, len(lines))),
               max(lines[k][5] for k in range(first, len(lines))), max(lines[k][6] for k in range(first, len(lines)))]
        regions.append((ascii(p["name"]), p["postal"], int(round(p["latitude"] * 100)), int(round(p["longitude"] * 100)),
                        first, len(lines) - first, *box))
    for name, kind, tol in SOURCES:
        for feat in load(folder, name):
            for line in lines_of(feat["geometry"] or {"type": "", "coordinates": []}):
                add_line(pts, lines, line, kind, tol)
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
        len(lines), len(pts), len(regions), len(cities), (len(pts) * 4 + len(lines) * 16 + len(regions) * 24 + len(cities) * 32) // 1024))


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(sys.argv[1])
