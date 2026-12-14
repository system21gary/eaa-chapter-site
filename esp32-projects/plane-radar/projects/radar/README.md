# ESP32 Plane Radar, version 1.0

A live plane radar on a Waveshare ESP32-S3-Touch-LCD-4.3B (800 x 480 touch
screen, 16 MB flash, 8 MB PSRAM). It shows the aircraft around an airport,
the gliders around it too, what is arriving and departing, the weather and the runway in use.
It also shows the same picture on any phone, tablet or TV in the house.

Built over lessons 01 to 25 (Jira epic GJA-1007, lessons in `../../`),
starting from Waveshare's own LVGL v8 demo (tag `skeleton-v0`, see
NOTICE.md). What changed in each version: [RELEASE-NOTES.md](RELEASE-NOTES.md).

## Using it

### The screen

| Where | What | Touch |
|---|---|---|
| Left, the round radar | Aircraft around the centre airport, coloured by altitude, with 3-minute trails; gliders as glider shapes; the runways, the wind arrow and the runway in use | Tap an aircraft to choose it |
| Top-left corner of the radar | The centre airport's code | Tap: the airport picker (presets, Recent, or type any code) |
| Top right, **Flights** | Everything shown, nearest first | Tap a row to choose it; drag to scroll |
| Top right, **Movements** | Arriving, departing and a log for the airport being watched | Tap a flight in it. **Hold** the tab: keep watching this airport while the radar moves elsewhere |
| Top right, **Wx** | The airport's weather (its own AWOS at 5B2, otherwise the nearest METAR), the TAF, wind on each runway, the runway in use | Drag to scroll |
| Bottom middle | The chosen aircraft: callsign, registration, altitude, speed, route | Tap: its full page (type, airline, route, where it is) |
| Bottom right | Local time (tap: 12 or 24 h), Zulu time, how many aircraft, the range, the gear | Range: 5 to 100 nm. Gear: Settings |

**Settings (the gear):**
- brightness;
- time zone (UK or US East) and 12/24 h;
- **Screen off** (tap anywhere to wake it);
- **Debug**;
- **Wi-Fi setup** (hold it);
- the sweep on or off;
- **Source**: ADS-B, OGN or Both.

Below the buttons: the date, the address on the network, uptime, boot count,
memory, each data source's latest news, and the version.

A **red gear** means a crash report is waiting: open Settings to read it, and
tap it to clear it.

### First start: Wi-Fi from a phone

With no Wi-Fi saved, the radar starts its own network and shows a QR code.
1. Scan it with a phone. The phone joins and opens the setup page (the
   password is on the screen and is new each time).
2. Choose your Wi-Fi, type its password and press Save.
3. The radar restarts and joins your Wi-Fi.

To change networks later: Settings, then **hold** "Wi-Fi setup".

### On the network

| Address | What |
|---|---|
| `http://planeradar.local/` (or its IP address, shown in Settings) | The settings page: site, centre, home position, range, time zone, night hours, data source, updates |
| `/mirror` | The radar mirror, for a TV, tablet or laptop. Keys: F full screen, Up/Down choose, Enter full page, Esc back |
| `/health` | How the board is doing: memory, Wi-Fi, each data source, the last 48 hours |

The pages answer only on the home network.
- **Router's device list:** the radar shows up as **planeradar**. Give it a
  fixed address there (a "DHCP reservation") if a TV keeps a bookmark, since
  some TV browsers can't open `.local` names.
- **Two radars on one network** need different names: change
  `RADAR_HOSTNAME` in `main/main.c`.

### Night

The screen dims at night (23:00 to 06:00 at home), or switches off (the club
profile, 22:00 to 07:00). Both are set on the settings page. A tap wakes it
for 5 minutes.

### When something is wrong

- **A banner on the radar** says plainly what's missing:
  - no Wi-Fi;
  - no new traffic for 15 s, then for minutes;
  - no gliders from OGN.
- **The radar restarts by itself** if it freezes: the screen after 10 s
  without a beat, or a data task stuck past its patience. Settings then says
  why ("Last restart: ...").
- **`/health`** shows whether anything is getting worse over hours.

## Data, and the rules that come with it

| Source | For | Terms |
|---|---|---|
| [adsb.fi](https://adsb.fi) | Aircraft (ADS-B) | Personal, non-commercial use; not republished |
| [Open Glider Network](https://www.glidernet.org) | Gliders; its Devices Database for names | Aircraft marked no-track are never shown; those not to be identified show without a name |
| [hexdb.io](https://hexdb.io), [adsbdb.com](https://www.adsbdb.com) | Routes and airlines, as guesses | Checked against the aircraft's position before shown |
| [aviationweather.gov](https://aviationweather.gov) | METAR and TAF | Every 10 minutes |
| [saiawos.com](https://online.saiawos.com/5B2/desktop/index.html) | 5B2's own AWOS, each minute | Not a published service; "advisory use only" |
| [OurAirports](https://ourairports.com) | The airport and runway table (`tools/`) | Public domain |

The radar is for interest. It is never a source for flight planning or a weather briefing.

## Updating

1. Raise `PROJECT_VER` in `CMakeLists.txt`.
2. Build.
3. On the settings page, under **Update**, choose `build\lvgl_porting.bin` and install it.

A new version runs "on trial". If it hasn't reached Wi-Fi and run a healthy
minute within 3 minutes, the board goes back to the version before by itself.

To flash by USB instead: `Ctrl+E` then `D` in VS Code.

## Building

Open **this folder** in VS Code (File, Open Folder), with ESP-IDF **v5.5.2**,
target **esp32s3**, port **COM5**, flash method **UART**. The first build
downloads LVGL and Waveshare's display components.

In a CoderFlow container: `../../../container/RUNBOOK.md`.

### Where things are

| File | What |
|---|---|
| `main/main.c` | The start (`app_main`), Wi-Fi, the name on the network, the queue into the screen |
| `main/ui.h` | What the screen's files share, grouped by file. Start here |
| `main/ui.c` | Builds the screen; the tabs |
| `main/ui_widgets.c` | Panes, text, buttons, list rows |
| `main/ui_settings.c` | Saved settings (NVS), brightness, the clock, night mode, the Settings panel, the settings page's values |
| `main/ui_radar.c` | The radar: rings, sweep, runways, aircraft, halo, trails, decluttering |
| `main/ui_flights.c` | Flights tab, detail pane, full page |
| `main/ui_movements.c` | Movements tab |
| `main/ui_wx.c` | Wx tab, the weather chip, wind arrow, runway in use |
| `main/ui_picker.c` | Choosing the airport |
| `main/ui_status.c` | Live data in, the banner, each feed's health |
| `main/ui_system.c` | Memory report, Debug panel, updates on trial, crash reports, Wi-Fi setup panel, the board's vitals |
| `main/ui_mirror.c` | The picture as JSON for the mirror |
| `main/adsb.c`, `adsb_parse.c` | adsb.fi, every 5 s, in its own task |
| `main/ogn.c`, `ogn_parse.c`, `ddb.c` | OGN gliders, and their names |
| `main/routes.c`, `route_info.c` | Routes and airlines |
| `main/movements.c` | Arrivals and departures (pure C) |
| `main/runway_use.c` | Which runway is in use, from the traffic (pure C) |
| `main/weather.c`, `wx.c`, `metar.c`, `awos.c` | METAR and TAF, a METAR reader, the AWOS feed |
| `main/airports.c`, `airports_data.c` | The airport table (generated by `tools/make_airports.py`) |
| `main/traffic.c`, `geo.c` | The aircraft table; distances and bearings |
| `main/portal.c`, `webconfig.c`, `web_util.c` | Wi-Fi setup from a phone; the settings page |
| `main/mirror.c`, `mirror_json.c`, `mirror.html` | The mirror: `/data.json` and `/mirror` |
| `main/vitals.c`, `health.html` | The board's vitals: `/health.json` and `/health` |
| `main/health.c` | Watchdogs; why it restarted |

The rule from lesson 04 still holds: only the screen task (LVGL) touches the
screen. Other tasks post to a queue or keep their own data behind a lock.

### Making a smaller radar from this one

1. Fork the folder.
2. In `ui.c`'s `build_ui()`, leave out the parts you don't want.
3. Delete their `ui_*.c` files and their groups in `ui.h`.
4. Remove them from `main/CMakeLists.txt` and build. The compiler points at
   the few places left that call them, mostly `adsb_timer_cb()` in
   `ui_status.c` and `mirror_timer_cb()`.

A data task you don't need (OGN, routes, weather) is one line in `app_main()`.

## A long test (48 hours)

1. Leave the radar running on a busy airport.
2. Open `/health` now and then. It keeps one memory sample an hour for 48
   hours, and the serial monitor logs one "Vitals, hour N" line an hour.
3. Read it:

| What to look at | What it tells you |
|---|---|
| "Lowest since the start" | Should flatten after the first hour. If it keeps falling, something is leaking |
| Each source's "Last data" | Should stay small. A growing age means a feed stopped quietly |
| Wi-Fi drops and "Started" | Should stay still. A restart the board chose says why on the Settings panel |
