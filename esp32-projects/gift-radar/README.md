# Mom's Radar, version moms-1.0

Mom's Christmas radar (first called Gift Radar): a simplified fork of the ESP32 Plane Radar 1.0
(`../plane-radar/projects/radar`). It is built for someone who presses
buttons and then gets lost, so nothing on the screen can lead her anywhere
she can't get back from with one tap.

Board: Waveshare ESP32-S3-Touch-LCD-4.3B (800x480 touch screen), the same as
the Plane Radar. Network name: **mumsradar**.

## Using it

### The screen

Two big buttons down the right-hand side, always naming the **other two**
windows (no button for the one she's on). On Weather they say Planes and
Where's Gary?; on Planes, Weather and Where's Gary?; on Where's Gary?,
Weather and Planes. The Weather button reads "Time and Weather". The Where's Gary? button says how Gary is: "Gary's in
the air" while he flies, otherwise "Gary flew today" or "Gary isn't flying
today" (still opening his last flight). One press shows that window, and the screen stays there
until another button is pressed. There are no other buttons, menus or
settings on the screen, apart from **+** and **-** on Gary's map, **Zoom** on
the radar (15, 25, 50 nm and round again; kept after a restart) and a
half-second hold on the Weather clock (see below).

| Window | Shows |
|---|---|
| **Weather** (blue) | An analogue clock with a sweeping second hand (see "The clocks" below) with "New York 8:25 pm" under it (Gary's time), the day and date ("Tuesday 15", with "December" under it, both lined up on the left), Solihull's weather now in big type ("12° Cloudy", "Feels like 9°. Breezy") and three cards: Today, Tomorrow and the day after |
| **Planes** (green) | The radar round Birmingham Airport: its runways, and only the aircraft within range, each with its airline ("easyJet", "Police", "Air Ambulance"), or the maker for a light aircraft ("Piper"), and under that, smaller, its height in thousands of feet with a solid triangle for climbing, descending or level ("32k ▼", "1.5k ▶"), taking turns every 2.5 seconds with its speed ("345 mph") and its type ("A380", "737 MAX 8"); how many are flying; a **Zoom** button at the bottom of the side, under the words |
| **Where's Gary?** (orange) | Gary on a map: where he is if he's flying, otherwise his last flight. Includes which state he's over, how high, how fast (mph), how long, the time in New York and how far away he is |

It always starts on Weather, after a power cut or a restart.

### Gary's map

Land filled in dark sage and sea and lakes in deep blue, with a fine edge
where they meet; rivers, state and country lines, each state's two letters (NY,
VT) in faint type, towns and cities, airports, and Gary's track as a thin
orange line with an aeroplane at its head (a glider for N177RF, a motor-glider
for the Pipistrel), pointing the way he's going
(grey once he's landed).
Before any flight it shows the country round Albany International Airport.
Once there is one, Gary is always in the middle, and it opens far enough out to show the whole
flight round him. **+** zooms in (to about 2 miles across the scale bar) and
**-** zooms out (to the whole Northeast). Rivers and
small towns drop out as it zooms out, so it never gets crowded. It goes back
to the whole flight each time the window is opened, and after 2 minutes
without a touch.

### "Gary is flying!"

When Gary takes off in either aircraft, a box asks **"Gary is flying! Would
you like to see where?"** with two buttons:

- **Yes, show me** opens Where's Gary?
- **Not now** closes it. It asks again in an hour if he's still up.

It asks once per flight, never at night, and not if she's already looking at
Where's Gary?. Nothing behind the box responds to a tap while it's showing.

| Aircraft | Type | Seen by |
|---|---|---|
| N40CQ (ICAO `a4aa89`) | Pipistrel Sinus motor-glider, called "the Pipistrel" on screen | ADS-B, from adsb.fi, every 30 s (every 10 s while either is flying) |
| N177RF (ICAO `a134ab`) | Standard Cirrus glider | ADS-B as above, and its OGN trackers from the Open Glider Network |

While he's flying, the aeroplane on the map glides between positions: from
the newest one heard, along its track at its speed, for up to 20 seconds
(like the Planes window), and jumps to the real position when the next one
arrives. The track keeps a point every 20 seconds; the aeroplane is always on
the newest position, joined to the track.

N177RF's trackers aren't written into the code. Once a day the radar asks the
[OGN Devices Database](https://ddb.glidernet.org/download/?registration=N177RF)
for every device registered to N177RF, and listens for all of them (up to 8).
A tracker added or swapped there is followed from the next day. On
15 December 2026 it listed four OGN trackers: `830C7C`, `9DC560`, `B67161`
and `C622A0`. `/health` shows how many it found.

The radar keeps each aircraft's last flight in its own memory (up to 240
points, saved every 10 minutes while flying and on landing), so the map
survives a power cut.

### The clocks

Holding a finger on the Weather clock for **half a second** opens the big
clock: the night clock's picture over the whole screen (no buttons), at the
normal brightness by day. A half-second hold anywhere on it goes back to
Weather. A quick tap does nothing, so it never changes by accident.

The big clock isn't kept after a restart (every start opens on Weather). If night comes while the big clock shows, it
becomes the night clock, dimmed as usual.

Top right of the big clock is a moon (by day) or a sun (at night). A tap on
the moon starts night early: the screen dims to the night brightness and a
tap elsewhere brings the windows back, as at night. A tap on the sun ends
night early: the clock stays, at the normal brightness. Either lasts only
until the next timed switch (22:00 or 07:00, or the hours set on the
settings page): then the timetable is in charge again. A restart forgets it.

### Night

From 22:00 to 07:00 the whole screen becomes a big analogue clock, dimmed to
30%, with the day, date and year, and New York's time at the bottom ("New York"
over "6:25 am", the same size as the date). A tap brings the windows back for 5 minutes. The
hours and brightness can be changed on the settings page.

### Wi-Fi

- **First start, or a new house:** the screen says "I need the Wi-Fi" and
  shows a QR code. Someone with a phone scans it, picks the Wi-Fi, types its
  password and presses Save. The radar restarts and joins.
- **When the Wi-Fi drops:** after a minute an amber strip says so; the radar
  keeps trying by itself. After 10 minutes the strip adds a **Wi-Fi setup**
  button, which works only if **held for 3 seconds** (a quick press just says
  "Keep a finger on it for 3 seconds"). The old Wi-Fi is kept: if nobody
  finishes setup within 15 minutes, the radar restarts and tries the old one
  again.
- **Any time, by hand (the hidden way):** hold a finger on the Weather
  window's clock for **10 seconds**. The big clock opens after half a
  second as usual; keep holding, and at 4 seconds it closes again and a
  countdown shows over the clock ("Keep holding, Wi-Fi setup in 5"); letting go cancels it. At 10
  the radar restarts into the QR code screen. The old Wi-Fi is kept, with
  the same 15-minute fallback.
- **Changing it from home:** the settings page has a Wi-Fi section.

The setup network is called **Radar-Setup**; its password is on the screen
and is new each time.

## The settings page (for Gary, or whoever helps)

On the same Wi-Fi: `http://mumsradar.local/` (or the IP address from the
router's device list).

| Section | What |
|---|---|
| Screen | Brightness, night clock hours and brightness, 12-hour clock |
| Planes | Radar range (15, 25 or 50 nm); the sweep on or off |
| Where's Gary? | **Pretend Gary is flying**: a 3-minute pretend flight round Saratoga, to try the popup and the map. Nothing is saved |
| | **Test with a real aircraft**: type any aircraft's hex code (ICAO address, from [globe.adsb.fi](https://globe.adsb.fi/)) and the radar follows it as Gary for an hour, in N40CQ's place: the popup, the map and the words work as for real. Until it has flown, the window and the page say what has been heard ("Not heard yet", "on the ground"); during the test the window shows only the test aircraft. For a test (and the pretend flight) the popup comes once whatever: at night, after "Not now", even with Where's Gary? open. Nothing is saved; **Stop the test** ends it sooner |
| Wi-Fi | Change to another network |
| Update | Install a new build over Wi-Fi |

`/health` shows how the board is doing: memory, Wi-Fi, each data source, the
last 48 hours. The pages answer only on the home network.

## When something is wrong

- **It restarts by itself** if it freezes (screen watchdog, and each data task
  has a patience). Then it carries on.
- **Old weather:** an amber line at the bottom says when the forecast is from
  if it is more than 3 hours old (the line is empty otherwise).
- **No planes:** after a minute without data the radar clears; without the
  internet the side panel says "Waiting for the internet".
- Unplugging it and plugging it back in is always safe.

## Data, and the rules that come with it

| Source | For | Terms |
|---|---|---|
| [adsb.fi](https://adsb.fi) | Aircraft round EGBB; N40CQ and N177RF | Personal, non-commercial use; not republished. Never more than one request a second |
| [Open Glider Network](https://www.glidernet.org) | N177RF's trackers, found by registration in its Devices Database once a day | Devices marked not to be tracked, and beacons with the no-track or stealth bit, are ignored; nothing is used until the database has answered |
| [Open-Meteo](https://open-meteo.com), Met Office model (`ukmo_seamless`) | Solihull's weather and 4-day forecast, every 30 minutes | Free for non-commercial use under 10,000 calls a day; CC BY 4.0 (credited here; this is a private, non-commercial build) |
| [Natural Earth](https://www.naturalearthdata.com) | The map: outlines, states and provinces, towns of 20,000 or more, North America only (`tools/make_map.py`) | Public domain |
| [OurAirports](https://ourairports.com) | Airports and runways in Britain, the US and Canada (`tools/make_airports.py`) | Public domain |

It's for interest only, never for flight planning or a weather briefing.

## Building and flashing

Open **this folder** (`esp32-projects/gift-radar`) in VS Code with ESP-IDF
**v5.5.2**, target **esp32s3**, port **COM5**, flash method **UART**. The
first build downloads LVGL and Waveshare's display components.

- **The first time, flash by USB** (`Ctrl+E` then `D`). It's a new project
  (`moms_radar`), so a Plane Radar board won't accept it over the air.
  Nor will a board still running a Gift Radar build (`gift_radar`, the
  old name): flash that one by USB once too.
- The Wi-Fi saved by a Plane Radar is kept (same storage), so a board that
  has been a Plane Radar joins straight away.
- **Later updates:** raise `PROJECT_VER` in `CMakeLists.txt`, build, then on
  the settings page under **Update** choose `build\moms_radar.bin`. A new
  version runs on trial: if it hasn't reached Wi-Fi and run a healthy minute
  within 3 minutes, the board goes back to the version before by itself.

In a CoderFlow container: `../../docs/esp32-plane-radar/container/RUNBOOK.md`.

### Tests on a PC

`sh tools/test_host.sh` compiles and runs the parts that don't need the
board: the forecast reader (against `tools/fixtures/open-meteo-solihull.json`),
the flight recorder, the OGN beacon reader and the state lookup.

### Where things are

| File | What |
|---|---|
| `main/main.c` | Start-up, Wi-Fi, the network name, the tasks |
| `main/ui.c`, `ui.h` | The three windows and the buttons |
| `main/ui_home.c`, `ui_clock.c`, `font_clock_56.c` | Weather window and the clock (analogue; the digital face is still in the code, unused) |
| `main/ui_radar.c`, `ui_planes.c` | The radar and its side panel; the airline-name table is in `ui_planes.c` |
| `main/ui_gary.c` | Where's Gary?: the map, the words and the popup |
| `main/ui_settings.c` | Settings, the night clock |
| `main/ui_system.c` | Updates on trial, crash notes, the offline strip, Wi-Fi setup screen |
| `main/gary.c`, `gary_track.c` | Following N40CQ and N177RF; the flight recorder |
| `main/forecast.c`, `forecast_parse.c` | Open-Meteo |
| `main/adsb.c` | adsb.fi: the area round EGBB, and Gary's two aircraft |
| `main/webconfig.c`, `portal.c`, `healthweb.c` | The settings page, the phone setup page, `/health` |
| `main/internal_stack.c` | Runs the OTA calls that map flash on an internal-RAM stack (they crash from a PSRAM stack) |
| `main/map_data.c`, `map.c` | Generated by `tools/make_map.py` from Natural Earth 1:10m (fine detail over the lower 48); which state a position is in |

To follow different aircraft, change `AIRCRAFT` in `main/gary.c` (and the OGN
IDs there). To change the town, change the forecast position in
`main/forecast.c`, `HOME_LAT`/`HOME_LON` in `main/ui_gary.c` and the airport
in `app_main`.

## Limits

- It can't see flights made while it was switched off or offline.
- OGN coverage is patchy away from gliding sites; N177RF may show only part
  of a flight.
- Airline names come from a short table; other aircraft show their callsign.
