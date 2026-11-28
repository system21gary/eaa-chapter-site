# adsb-desktop (ticket 11, GJA-1018)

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
