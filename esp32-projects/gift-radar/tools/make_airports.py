#!/usr/bin/env python3
"""
Mom's Radar - build the airport table from OurAirports (from Plane Radar 1.0,
ticket 18). The gift needs Britain (EGBB, the radar) and North America
(Gary's map), so only COUNTRIES are kept.

    python tools/make_airports.py        downloads airports.csv and runways.csv (once),
                                         writes main/airports_data.c

OurAirports (https://ourairports.com/data/) is public domain. Which airports:
  - every large and medium airport with a 3-4 character code in COUNTRIES,
  - small airfields with a proper 4-letter ICAO code (EGBW-style) in the
    countries in SMALL_COUNTRIES (the UK),
  - US fields known by a K-code (K5B2 is shown as 5B2), and a few by name.
Names are made plain ASCII (the screen's font has no accents).
Each airport also gets a small runway diagram (ticket 18, stage 4): the
runways' real layout and directions, scaled so the airport fits about 56
pixels across (a long runway fills it; a short field's runways look short).
Ticket 23 (weather): each runway also gets its two names ("15", "33") and
its direction in degrees TRUE, for headwind and crosswind (RUNWAY_INFO[]).
Ticket 24 (runway in use): and where it really is, to scale: its middle in
feet east and north of the airport, and its length, so an aircraft can be
seen lined up with it.
Run it again to refresh the data; then build as usual.
"""
import csv, math, os, re, sys, unicodedata, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, '..', 'main', 'airports_data.c')
URL = 'https://davidmegginson.github.io/ourairports-data/'          # airports.csv, runways.csv

# Checked against an official source: these win over OurAirports.
OVERRIDES = {
    'EGBB': {'elev': 339},          # UK AIP EGBB AD 2.2, AIRAC 26 Nov 2026 (OurAirports says 327)
}
EXTRA = {'4B0'}                     # small fields we want whatever their code looks like
# Only these countries: Britain for the radar, the US and Canada for Gary's
# map. Add one (e.g. 'FR') if Gary flies there.
COUNTRIES = {'GB', 'US', 'CA'}
# Small airfields are many (42,000+) and cost flash: those with a proper
# 4-letter ICAO code in these countries only.
SMALL_COUNTRIES = {'GB'}

def plain(s):
    s = s.replace('–', '-').replace('—', '-').replace('’', "'")
    s = ''.join(c for c in unicodedata.normalize('NFKD', s) if not unicodedata.combining(c))
    s = s.replace('Ł', 'L').replace('ł', 'l').replace('Ø', 'O').replace('ø', 'o').replace('ß', 'ss')
    return ''.join(c if 32 <= ord(c) < 127 else '?' for c in s).replace('\\', '/').replace('"', "'")

def fetch(name):
    path = os.path.join(HERE, name)
    if not os.path.exists(path):
        print('Downloading', URL + name)
        urllib.request.urlretrieve(URL + name, path)
    return list(csv.DictReader(open(path, encoding='utf-8')))

def num(x):
    try: return float(x)
    except (TypeError, ValueError): return None

def heading(r, coords):
    """Ticket 23: runway r's direction from its 'le' end to its 'he' end,
    degrees TRUE, and whether it's only approximate. Best: from the two
    ends' positions. Next: OurAirports' le_heading_degT, if it agrees with
    the runway's number (a few are plain wrong: Benalla's 17L says 060).
    Last: the number itself ("15" -> 150), which is MAGNETIC: within
    about 20 degrees almost everywhere, so marked approximate."""
    digits = re.sub(r'[^0-9]', '', r['le_ident'])
    by_number = int(digits) * 10 % 360 if digits and 1 <= int(digits) <= 36 else None
    if coords:
        e1, n1, e2, n2 = coords
        if (e1, n1) != (e2, n2):
            return round(math.degrees(math.atan2(e2 - e1, n2 - n1))) % 360, 0
    h = num(r['le_heading_degT'])
    if h is not None and (by_number is None or abs((h - by_number + 180) % 360 - 180) <= 30):
        return round(h) % 360, 0
    if by_number is not None:
        return by_number, 1
    return 0, 1

def names(r):
    """The two ends' names as painted on the runway: "15", "33", "09L"."""
    clean = lambda x: re.sub(r'[^0-9A-Za-z]', '', x or '')[:3].upper()
    return clean(r['le_ident']), clean(r['he_ident'])

def where(seg, guessed):
    """Ticket 24: a runway's middle (feet east, north of the airport) and its
    length in feet, to scale. 'guessed' = 1 when its ends aren't known (it was
    put beside its partner, or at the airport): then only roughly there."""
    e1, n1, e2, n2 = seg
    clip = lambda v: max(-32767, min(32767, round(v)))         # int16: +-5.4 nm is plenty
    return (guessed, clip((e1 + e2) / 2), clip((n1 + n2) / 2), min(65535, round(math.hypot(e2 - e1, n2 - n1))))

def diagram(lat0, lon0, rwys):
    """Runways -> ([(x1, y1, x2, y2), ...], [(le, he, hdg, approx), ...]) in
    pixels around the airport, north up, (x1, y1) being the 'le' end.
    Not to scale: the airport is fitted to a fixed size, so it stays readable
    at every range; a 12,000 ft runway fills it, shorter fields look smaller."""
    k = math.cos(math.radians(lat0))
    segs, placed, info = [], {}, []
    for r in rwys:                                             # 1: runways with both ends known
        a = (num(r['le_latitude_deg']), num(r['le_longitude_deg']), num(r['he_latitude_deg']), num(r['he_longitude_deg']))
        if None in a: continue
        e1, n1 = (a[1] - lon0) * 60 * k * 6076, (a[0] - lat0) * 60 * 6076   # feet east, north
        e2, n2 = (a[3] - lon0) * 60 * k * 6076, (a[2] - lat0) * 60 * 6076
        segs.append([e1, n1, e2, n2])
        info.append(names(r) + heading(r, (e1, n1, e2, n2)) + where((e1, n1, e2, n2), 0))
        placed[re.sub(r'[^0-9]', '', r['le_ident'])] = ((e1 + e2) / 2, (n1 + n2) / 2, math.atan2(e2 - e1, n2 - n1))
    for r in rwys:                                             # 2: the rest: direction from the number
        if None not in (num(r['le_latitude_deg']), num(r['he_latitude_deg'])): continue
        digits = re.sub(r'[^0-9]', '', r['le_ident'])
        if not digits or not (1 <= int(digits) <= 36): continue
        half = (num(r['length_ft']) or 2000) / 2
        if digits in placed:                                   # beside its parallel partner, same direction
            cx, cy, hdg = placed[digits]
        else:                                                  # "08" -> about 80 degrees (magnetic: close enough)
            cx, cy, hdg = 0, 0, math.radians(int(digits) * 10)
        side = {'L': -1, 'R': 1}.get(r['le_ident'][-1:], 0)
        cx += side * 700 * math.cos(hdg); cy -= side * 700 * math.sin(hdg)
        dx, dy = half * math.sin(hdg), half * math.cos(hdg)
        segs.append([cx - dx, cy - dy, cx + dx, cy + dy])
        if digits in placed:                                   # its partner's measured direction
            info.append(names(r) + (round(math.degrees(hdg)) % 360, 0) + where(segs[-1], 1))
        else:
            info.append(names(r) + heading(r, None) + where(segs[-1], 1))
    if not segs: return [], []
    xs = [v for s in segs for v in (s[0], s[2])]; ys = [v for s in segs for v in (s[1], s[3])]
    mx, my = (min(xs) + max(xs)) / 2, (min(ys) + max(ys)) / 2  # centre the drawing on the runways
    extent = max(max(abs(x - mx) for x in xs), max(abs(y - my) for y in ys), 1)
    longest = max(num(r['length_ft']) or 0 for r in rwys)
    size = 12 + 16 * min(1.0, longest / 12000)               # half-size in pixels: 12..28
    f = size / extent
    return [(round((s[0] - mx) * f), round(-(s[1] - my) * f), round((s[2] - mx) * f), round(-(s[3] - my) * f)) for s in segs], info

def main():
    if len(sys.argv) > 1: print('(the CSV files are now found or downloaded in tools/)')
    rows = fetch('airports.csv')
    by_airport = {}
    for r in fetch('runways.csv'):                             # open, real runways only
        if r['closed'] == '1' or (num(r['length_ft']) or 0) <= 0: continue
        if r['surface'].upper().startswith('W') or r['le_ident'].upper().startswith('H'): continue   # water, helipads
        by_airport.setdefault(r['airport_ident'], []).append(r)
    typeable = lambda c: bool(re.fullmatch(r'[A-Z0-9]{3,4}', c or ''))
    keep = []
    for r in rows:
        t, ident = r['type'], r['ident']
        if r['iso_country'] not in COUNTRIES and ident not in EXTRA: continue
        if t in ('large_airport', 'medium_airport') and typeable(ident): pass
        elif t == 'small_airport' and r['iso_country'] in SMALL_COUNTRIES and re.fullmatch(r'[A-Z]{4}', ident): pass
        elif t == 'small_airport' and r['iso_country'] == 'US' and re.fullmatch(r'K[0-9][A-Z0-9]{2}', ident): pass
        elif ident in EXTRA: pass
        else: continue
        local = r['local_code'] if typeable(r['local_code']) else ''
        # K5B2 -> 5B2, as pilots say it (only K + a code with a digit: KALB stays KALB)
        code = local if local and ident == 'K' + local and re.search(r'[0-9]', local) else ident
        icao = r['icao_code'] if typeable(r['icao_code']) else (ident if len(ident) == 4 else '')
        iata = r['iata_code'] if re.fullmatch(r'[A-Z0-9]{3}', r['iata_code'] or '') else ''
        try:
            lat, lon = float(r['latitude_deg']), float(r['longitude_deg'])
            elev = int(float(r['elevation_ft'])) if r['elevation_ft'] else 0
        except ValueError:
            continue
        o = OVERRIDES.get(ident, {})
        elev = o.get('elev', elev)
        rank = {'large_airport': 0, 'medium_airport': 1}.get(t, 2)
        name = plain(r['name'])
        for cut in (' International', ' Airport', ' Airfield'):     # too long for the picker? tidy it
            if len(name) > 40: name = name.replace(cut, '')
        segs, info = diagram(lat, lon, by_airport.get(ident, []))
        keep.append((code, icao, iata, name[:40].rstrip(), lat, lon, elev, rank, segs, info))
    keep.sort(key=lambda k: k[0])
    with open(OUT, 'w', encoding='ascii') as f:
        f.write('/*\n * ESP32 Plane Radar - airports_data.c: GENERATED by tools/make_airports.py.\n')
        f.write(' * Do not edit by hand: change the script and run it again.\n')
        f.write(f' * {len(keep)} airports from OurAirports (public domain, ourairports.com/data).\n */\n')
        f.write('#include "airports.h"\n\n')
        f.write('/* Runway diagrams: x1, y1, x2, y2 in pixels from the airport, north up (not to scale). */\n')
        f.write('const runway_t RUNWAYS[] = {\n')
        first = []
        n = 0
        for k in keep:
            first.append(n)
            for seg in k[8]:
                f.write('{%d,%d,%d,%d},' % seg); n += 1
            if k[8]: f.write('\n')
        f.write('{0,0,0,0}};\n\n')
        f.write('/* Ticket 23: every runway\'s names and direction, in the same order as RUNWAYS[]:\n')
        f.write(' * le, he, degrees true from le to he, 1 = approximate (from the number);\n')
        f.write(' * ticket 24: 1 = position guessed, middle (feet east, north of the airport), length (feet). */\n')
        f.write('const runway_info_t RUNWAY_INFO[] = {\n')
        for k in keep:
            for le, he, hdg, approx, guessed, east, north, length in k[9]:
                f.write('{"%s","%s",%d,%d,%d,%d,%d,%d},' % (le, he, hdg, approx, guessed, east, north, length))
            if k[9]: f.write('\n')
        f.write('{"","",0,0,0,0,0,0}};\n\n')
        f.write('/* code, icao, iata, name, lat, lon, elev ft, rank (0 large, 1 medium, 2 small),\n * runways: how many, first in RUNWAYS[]. Sorted by code. */\n')
        f.write('const airport_t AIRPORTS[] = {\n')
        for k, fi in zip(keep, first):
            code, icao, iata, name, lat, lon, elev, rank, segs, info = k
            f.write(f'{{"{code}","{icao}","{iata}","{name}",{lat:.6f}f,{lon:.6f}f,{elev},{rank},{len(segs)},{fi if segs else 0}}},\n')
        f.write('};\nconst size_t AIRPORT_COUNT = sizeof(AIRPORTS) / sizeof(AIRPORTS[0]);\n')
    print(f'Runway diagrams: {n} runways at {sum(1 for k in keep if k[8])} of {len(keep)} airports')
    print(f'Runway directions: {sum(1 for k in keep for i in k[9] if i[3])} of {n} approximate (from the runway number)')
    print(f'Runway positions: {sum(1 for k in keep for i in k[9] if i[4])} of {n} guessed (no ends in OurAirports)')
    far = [(k[0], i[0]) for k in keep for i in k[9] if 32767 in (abs(i[5]), abs(i[6]))]
    if far: print('Runways over 5.4 nm from their airport (clipped):', far[:10])
    print(f'Wrote {OUT}: {len(keep)} airports ({os.path.getsize(OUT) // 1024} KB of C source)')

if __name__ == '__main__':
    main()
