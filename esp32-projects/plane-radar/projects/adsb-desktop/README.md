# adsb-desktop (tickets 11, 14 to 17, 23, 24 and 25: GJA-1018, GJA-1021 to GJA-1024)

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

## OGN, the Open Glider Network (ticket 16): `ogn.mjs`

Gliders and tow planes carry FLARM, not ADS-B. OGN ground receivers pick it
up (and OGN trackers, PilotAware, Naviter devices) and publish APRS text
lines over plain TCP. `ogn.mjs` connects, prints, saves and sums up.

```
node ogn.mjs --file fixtures/ogn-sample.txt   # offline: a real capture, anonymised
node ogn.mjs EGBB --minutes 10 --save         # live: 80 km around Birmingham, saved to captures/
node ogn.mjs 5B2 --minutes 15                 # Saratoga County (check for the "5B2" receiver)
node ogn.mjs --anonymise captures/x.txt out.txt   # make a capture safe to share
node ogn.mjs EGBB --minutes 10 --ddb          # ticket 17: who are they? (the Devices Database)
node ogn.mjs --at -34.4,147.0 --km 300 --minutes 4 --ddb   # anywhere (latitude,longitude)
```

- Ticket 17, privacy (the same rules as the board's `ogn_present()`): a
  no-tracking or stealth bit means never shown; the Devices Database (DDB)
  must answer first; `tracked=N` means never shown; `identified=N` or not
  registered means shown without a name ("Glider"); otherwise the
  competition number, else the registration, else the address. OGADSB lines
  are ordinary ADS-B (public). `--ddb` asks only about addresses heard, 10
  per request, one request every 2 s; the 4.9 MB DDB is never downloaded.

- Server `aprs.glidernet.org`, port 14580. Read-only login (`pass -1`);
  filter `r/lat/lon/km`, in **kilometres**. The server sends "#" keep-alives
  about every 20 s; we send ours every 4 minutes and reconnect after a silent
  minute.
- Beacon types seen on 28 Nov 2026: `OGFLR` (FLARM), `OGNAVI` (Naviter: a
  16-bit flags field), `OGADSB` (ordinary ADS-B relayed by OGN: duplicates
  adsb.fi, so merge by ICAO address), and PilotAware (`PAW...`, tocall `APRS`).
- Privacy: owners can opt out of being shown in the OGN Devices Database.
  Positions still reach the servers, so raw captures are **not** published:
  `fixtures/ogn-sample.txt` has every aircraft address replaced by a made-up
  one (receiver beacons unchanged).
- Receiver "5B2": known to OGNrange (coverage data up to 21 Nov 2026, mostly
  weekends) but not transmitting during a 10-minute capture after dark on
  28 Nov 2026. Confirm on a club day. Around Birmingham, 86 receivers were
  heard, including one named "EGBB" 3.6 nm west of the airport.

Data: the Open Glider Network (https://www.glidernet.org).

## Weather (ticket 23): `weather.mjs`

The airport's METAR and TAF from aviationweather.gov, with the headwind and
crosswind on each runway. The same logic, line for line, as the board's
`wx.c` (lesson 23), and the runway directions come from the radar's own
`radar/main/airports_data.c`.

```
node weather.mjs                                  # EGBB (the radar's HOME)
node weather.mjs KALB                             # any airport in the radar's table
node weather.mjs 5B2                              # no METAR: the nearest within 50 nm (KSCH)
node weather.mjs EGBB --wind 290/18G30            # pretend wind: try the sums
node weather.mjs --file fixtures/weather-synthetic.json EGBB   # offline
node weather.mjs KALB --save                      # also keep the raw reply in captures/
```

- API: `https://aviationweather.gov/api/data/metar?format=json&taf=true&ids=KALB`
  (or `&bbox=lat0,lon0,lat1,lon1`, 3 decimals at most). 200 is JSON, 204 is
  "no report", 502 and 504 mean "try again soon", 429 is the rate limit
  (100 requests a minute; the board asks every 10 minutes).
- Fields that bite: `wdir` is a number, `"VRB"` or missing; `visib` is a
  number or `"10+"`; anything can be `null`.
- Wind is in degrees **true**; runway numbers are magnetic. Headwind and
  crosswind use the runway's true direction from its two ends' coordinates
  (`RUNWAY_INFO[]`, written by `radar/tools/make_airports.py`); `~` marks the
  ones only known from the runway number.
- `fixtures/weather-synthetic.json` is made-up: five awkward reports (gusts,
  fog, variable wind, a missing direction, nulls).

Data: aviationweather.gov (NOAA Aviation Weather Center). For interest, not a
briefing.

## Runway in use (ticket 24): `runways.mjs`

Which runway they are really using, from the traffic: the wind only says
which one they should (weather.mjs). An aircraft lined up with a runway,
low on final (up to 6 nm before the threshold) or climbing away (up to 4 nm
beyond the end), two positions in a row, is a movement on it; the last four
movements in the last hour vote. The same rules, line for line, as the
board's `radar/main/runway_use.c` (lesson 24).

```
node runways.mjs --file fixtures/runways-synthetic.jsonl EGBB   # offline: made-up traffic
node runways.mjs EGBB                                           # live, every 5 s (Ctrl+C to stop)
node runways.mjs EGLL                                           # two runways at once
node runways.mjs KJFK --save                                    # also keep the traffic in captures/
node runways.mjs EGBB --file captures/runways-EGBB-....jsonl    # play a saved recording again
```

- Runway positions (each runway's middle and length) come from the radar's
  airport table, `RUNWAY_INFO[]`, written by `radar/tools/make_airports.py`.
  Runways whose ends OurAirports doesn't know get a wider funnel.
- Live, it asks aviationweather.gov once for the wind, to say whether the
  runway in use has a headwind or a tailwind.
- `fixtures/runways-synthetic.jsonl` is made-up traffic at EGBB: arrivals and
  departures on 33 (one privacy-blocked), an overflight and a helicopter that
  don't count, then a change to 15. Recordings of real traffic stay in
  `captures/` (adsb.fi data: personal, non-commercial; not republished).


## The airport's own weather station (ticket 25): `awos.mjs`, `metar.mjs`

Saratoga County (5B2) has an AWOS that measures every minute but sends
nothing to aviationweather.gov, so weather.mjs shows Albany's (18 nm away).
Its maker, SAI, shows it on a web page, which gets its numbers from
`webgetjson.php`: about 1.4 KB of JSON with a METAR made fresh each minute.
`awos.mjs` reads that one line with `metar.mjs`, a METAR reader that works
from the text (aviationweather.gov's JSON comes decoded; this doesn't). The
same rules, line for line, as the board's `radar/main/metar.c` and `awos.c`
(lesson 25).

```
node awos.mjs --file fixtures/awos-5b2-synthetic.jsonl   # offline: made-up minutes, the awkward ones
node awos.mjs                                            # 5B2 now, and Albany's for comparison (and its TAF)
node awos.mjs --watch                                    # one line a minute (Ctrl+C to stop)
node awos.mjs --watch --save                             # ... and keep each reply in captures/
node metar.mjs "METAR EGBB 142250Z 20004KT 9999 FEW030 08/05 Q1019"   # any METAR, group by group
```

- Only the METAR line is read. The JSON's `timestamp` comes from the
  server's clock, which was 14 hours out; its `wndDir` wanders while the
  wind is calm.
- Missing values come as M (`MMMMMKT`, `09/MM`). A minute with no wind
  isn't used: the last good one stays. After 20 minutes with nothing new the
  board goes back to aviationweather.gov's nearest report.
- Airports with a feed are listed in `AWOS_SITES`, here and in
  `radar/main/awos.c`: just 5B2 for now.
- Polite: once a minute at most (SAI's page asks every 6 s). Not a published
  service, "advisory use only": for interest, never a briefing.
- `fixtures/awos-5b2-synthetic.jsonl` is made up: calm, a wind, variable, an
  "M" minute, gusts and snow, a broken reply, fog, then a station that stops
  for over 20 minutes.
