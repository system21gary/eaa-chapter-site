# adsb-desktop (tickets 11, 14 and 15: GJA-1018, GJA-1021, GJA-1022)

Desktop prototype of the radar's ADS-B feed. Prove the data on the PC first;
the board gets the same logic in ticket 12.

Needs Node.js 18 or newer (no packages to install).

```
node adsb.mjs --file fixtures/synthetic.json   # offline: parse a saved response
node adsb.mjs --once                           # one live fetch around EGBB, 25 nm
node adsb.mjs                                  # live, every 5 s (Ctrl+C to stop)
node adsb.mjs KALB 50                          # another centre (nm range)
node adsb.mjs --save                           # also keep raw responses in captures/
```

- Endpoint: `https://opendata.adsb.fi/api/v3/lat/{lat}/lon/{lon}/dist/{nm}`.
  `dist` is in **nautical miles** (max 250), verified 28 Nov 2026.
- Each line compares our distance (same formula as `radar/main/geo.c`) with
  adsb.fi's own `dst`; they agree within about 0.05 nm.
- Privacy: PIA/LADD aircraft (`dbFlags` 4 or 8) show as "Blocked", including
  when their callsign is their registration.
- `fixtures/synthetic.json` is made-up test data covering the awkward cases.
  Live captures go to `captures/`, which Git ignores (adsb.fi data is for
  personal, non-commercial use; we don't republish it).

Data: adsb.fi (https://adsb.fi). Public API limit: 1 request per second; this
program asks every 5 s and backs off (10, 20, 40, 60 s) on errors.

## Routes (ticket 14): `routes.mjs`

ADS-B carries no route. `routes.mjs` looks routes up on hexdb.io by callsign
and checks each one against where the aircraft really is, exactly as the
board does in `radar/main/route_info.c`.

```
node routes.mjs --offline        # made-up aircraft and answers, no network
node routes.mjs                  # live: adsb.fi around EGBB (50 nm), routes from hexdb.io
node routes.mjs KALB 25          # another centre and range (nm)
node routes.mjs --max 25         # look up more aircraft (default 12)
```

- Endpoint: `https://hexdb.io/api/v2/routes/{callsign}` (free, no key). The
  reply has origin and destination with names, codes and positions.
- Only airline-style callsigns are looked up (three letters, then a digit:
  `EZY12AB`); never privacy-blocked aircraft.
- A route is shown only if it **fits**: the aircraft within 50 nm of the
  great-circle line between the airports (5% of the route's length for long
  flights), and no more than 50 nm past either end. Otherwise: "Route
  unknown". Of 122 real routes around Birmingham (28 Nov 2026), 114 fitted;
  the 8 rejected were clearly wrong or doubtful (e.g. Paris to Doha on an
  aircraft at 4,000 ft near Stansted).
- Polite: one lookup per callsign ever (answers are kept in
  `captures/routes-cache.json`, which Git ignores), at most one a second.
- `fixtures/routes-synthetic.json` is made-up test data: a route that fits,
  one that doesn't, no route, a GA callsign and a privacy-blocked aircraft.

Data: hexdb.io (https://hexdb.io), free; please keep requests light.

## Movements (ticket 15): `movements.mjs`

ADS-B has no "landed" or "took off" messages. `movements.mjs` replays saved
polls through the same state machine as the board's
`radar/main/movements.c` and prints the Movements board: what is arriving,
and the last 8 arrivals and departures.

```
node movements.mjs fixtures/movements-synthetic.json --trace   # made-up scenarios, no network
node adsb.mjs EGBB 50 --save          # record (Ctrl+C after 30-60 minutes)
node movements.mjs captures --routes --trace                   # replay it, with routes
```

- EGBB elevation 339 ft and transition altitude 6,000 ft, from the UK AIP
  (EGBB AD 2, AIRAC 26 Nov 2026).
- "Lost" means no **new** position for 30 s: adsb.fi keeps repeating the
  last position (with `seen_pos` counting up) for about a minute after the
  receivers lose an aircraft. At Birmingham, arrivals are lost about 0.7 nm
  out and are not reported on the ground, so most landings are "ARR~"
  (inferred).
- `fixtures/movements-synthetic.json` is made-up data: six scenarios (seen
  landing, lost on final, departure from the ground, first seen after
  take-off, a go-around, a privacy-blocked jet).
