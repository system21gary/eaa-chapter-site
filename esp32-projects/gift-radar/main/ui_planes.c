/*
 * Mom's Radar · the Planes window: the radar (ui_radar.c) on the left, and a
 * narrow side that says in words what it shows. Also here: each adsb.fi
 * batch coming in, and the airline names on the labels. From 1.0's ui_status.c, without
 * the lists, the tabs and the banner. No wind arrow, so no METAR.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "forecast.h"
#include "gary.h"
#include "ui.h"

static const char *TAG = "planes";

QueueHandle_t adsb_queue;
#define STALE_S 15                         /* no new data for 15 s: say so */
#define DROP_S  60                         /* a minute: clear the radar rather than show old planes */
static int64_t last_data_us;
static uint32_t batches;
static lv_obj_t *count_label, *count_word, *reach_label, *note_label;

/* The Zoom button, at the bottom of the side, in line with "Planes near"
 * above it: 15, 25, 50 nm and round again, saved like the settings page's. */
#define SIDE_X 484                         /* the side: right of the radar */
#define ZOOM_W 88
#define ZOOM_H 56
static void side_show(void);
static void zoom_cb(lv_event_t *e) { range_next(); side_show(); }

/* --- Airline names ------------------------------------------------------------------
 * "Ryanair" means more than "RYR4TK". The first three letters of an airline's
 * callsign are its ICAO code: the ones seen most at Birmingham, then what
 * flies over it (Europe, the Gulf, the transatlantic tracks, cargo). Where an
 * airline flies for another (Malta Air for Ryanair), she sees the one she'd
 * recognise. */
static const struct { char code[4]; const char *name; } AIRLINES[] = {
    { "RYR", "Ryanair" }, { "RUK", "Ryanair" }, { "EZY", "easyJet" }, { "EJU", "easyJet" }, { "EZS", "easyJet" },
    { "BAW", "British Airways" }, { "EFW", "British Airways" }, { "CFE", "BA CityFlyer" }, { "SHT", "British Airways" },
    { "EXS", "Jet2" }, { "TOM", "TUI" }, { "LOG", "Loganair" }, { "EIN", "Aer Lingus" }, { "EAI", "Aer Lingus" },
    { "KLM", "KLM" }, { "KLC", "KLM" }, { "AFR", "Air France" }, { "DLH", "Lufthansa" }, { "UAE", "Emirates" },
    { "QTR", "Qatar Airways" }, { "THY", "Turkish" }, { "VLG", "Vueling" }, { "WZZ", "Wizz Air" }, { "WUK", "Wizz Air" },
    { "AUR", "Aurigny" }, { "BCI", "Blue Islands" }, { "SAS", "SAS" }, { "FIN", "Finnair" }, { "SWR", "Swiss" },
    { "AUA", "Austrian" }, { "TAP", "TAP Portugal" }, { "IBE", "Iberia" }, { "ICE", "Icelandair" },
    { "PGT", "Pegasus" }, { "SXS", "SunExpress" }, { "AIC", "Air India" }, { "PIA", "PIA" }, { "ETD", "Etihad" },
    { "VIR", "Virgin" }, { "ENT", "Enter Air" }, { "UKP", "Police" }, { "HLE", "Air Ambulance" },
    { "RRR", "RAF" }, { "DHK", "DHL" }, { "BCS", "DHL" }, { "UPS", "UPS" }, { "FDX", "FedEx" }, { "NPT", "West Atlantic" },
    /* More (December 2026): the same airlines' other codes, and those still showing as codes */
    { "MAY", "Ryanair" }, { "RYS", "Ryanair" }, { "LDM", "Lauda" }, { "EUK", "Aer Lingus" },
    { "TUI", "TUI" }, { "TFL", "TUI" }, { "JAF", "TUI" }, { "BLX", "TUI" }, { "WMT", "Wizz Air" }, { "WAZ", "Wizz Air" },
    { "EZE", "Eastern Airways" }, { "AWC", "Titan Airways" }, { "NOZ", "Norwegian" }, { "NSZ", "Norwegian" },
    { "TRA", "Transavia" }, { "TVF", "Transavia" }, { "VOE", "Volotea" }, { "AEA", "Air Europa" }, { "BEL", "Brussels Airlines" },
    { "LOT", "LOT Polish" }, { "BTI", "airBaltic" }, { "EWG", "Eurowings" }, { "CFG", "Condor" }, { "EDW", "Edelweiss" },
    { "AEE", "Aegean" }, { "ITY", "ITA Airways" }, { "CTN", "Croatia Airlines" }, { "AMC", "Air Malta" }, { "KMM", "KM Malta" },
    { "ASL", "Air Serbia" }, { "CSA", "Czech Airlines" }, { "ROT", "Tarom" }, { "CAI", "Corendon" }, { "CXI", "Corendon" },
    { "FHY", "Freebird" }, { "TKJ", "AJet" }, { "SVA", "Saudia" }, { "FDB", "flydubai" }, { "ABY", "Air Arabia" },
    { "GFA", "Gulf Air" }, { "OMA", "Oman Air" }, { "KAC", "Kuwait Airways" }, { "RJA", "Royal Jordanian" },
    { "MSR", "EgyptAir" }, { "RAM", "Royal Air Maroc" }, { "ELY", "El Al" }, { "BBC", "Biman" }, { "ALK", "SriLankan" },
    { "UZB", "Uzbekistan" }, { "AHY", "Azerbaijan" }, { "ETH", "Ethiopian" }, { "KQA", "Kenya Airways" },
    { "ACA", "Air Canada" }, { "TSC", "Air Transat" }, { "WJA", "WestJet" }, { "UAL", "United" }, { "AAL", "American" },
    { "DAL", "Delta" }, { "SIA", "Singapore" }, { "CPA", "Cathay Pacific" }, { "MAS", "Malaysia" }, { "THA", "Thai" },
    { "CCA", "Air China" }, { "CSN", "China Southern" }, { "CES", "China Eastern" }, { "KAL", "Korean Air" },
    { "BOX", "AeroLogic" }, { "CLX", "Cargolux" }, { "GEC", "Lufthansa Cargo" }, { "EAT", "DHL" }, { "ABR", "ASL Airlines" },
    { "TAY", "ASL Airlines" }, { "SWN", "West Atlantic" }, { "GTI", "Atlas Air" }, { "CKS", "Kalitta" },
    { "NJE", "NetJets" }, { "EJA", "NetJets" }, { "VJT", "VistaJet" }, { "RCH", "US Air Force" }, { "GAF", "German Air Force" },
};

/* Light aircraft call themselves by their registration ("GFIAT" for G-FIAT):
 * the maker means more to her ("Piper"), else the registration with its dash. */
static const struct { const char *desc; const char *name; } MAKERS[] = {
    { "PIPER", "Piper" }, { "CESSNA", "Cessna" }, { "TEXTRON AVIATION", "Cessna" }, { "DIAMOND", "Diamond" },
    { "CIRRUS", "Cirrus" }, { "BEECH", "Beechcraft" }, { "ROBIN", "Robin" }, { "SOCATA", "Socata" },
    { "GRUMMAN", "Grumman" }, { "MOONEY", "Mooney" }, { "VANS", "Van's" }, { "TECNAM", "Tecnam" },
    { "ROBINSON", "Helicopter" }, { "EUROCOPTER", "Helicopter" }, { "AIRBUS HELICOPTERS", "Helicopter" },
    { "AGUSTA", "Helicopter" }, { "LEONARDO", "Helicopter" }, { "BELL", "Helicopter" }, { "SIKORSKY", "Helicopter" },
    { "SCHEMPP", "Glider" }, { "SCHLEICHER", "Glider" }, { "GROB", "Grob" },
};

void plane_label(const aircraft_t *a, char *out, size_t len)
{
    const char *c = a->callsign;
    bool airline = strlen(c) >= 4 && c[0] >= 'A' && c[0] <= 'Z' && c[1] >= 'A' && c[1] <= 'Z'
                   && c[2] >= 'A' && c[2] <= 'Z' && c[3] >= '0' && c[3] <= '9';
    for (size_t i = 0; airline && i < sizeof(AIRLINES) / sizeof(AIRLINES[0]); i++) {
        if (strncmp(c, AIRLINES[i].code, 3) == 0) { strlcpy(out, AIRLINES[i].name, len); return; }
    }
    char bare[sizeof(a->reg)];                                 /* the registration without its dash */
    size_t k = 0;
    for (const char *r = a->reg; *r && k + 1 < sizeof(bare); r++) if (*r != '-') bare[k++] = *r;
    bare[k] = '\0';
    bool by_reg = !c[0] || (bare[0] && strcmp(c, bare) == 0);
    if (by_reg) {
        if (a->category == 3) { strlcpy(out, "Helicopter", len); return; }
        for (size_t i = 0; i < sizeof(MAKERS) / sizeof(MAKERS[0]); i++) {
            if (strncmp(a->desc, MAKERS[i].desc, strlen(MAKERS[i].desc)) == 0) { strlcpy(out, MAKERS[i].name, len); return; }
        }
        if (a->reg[0] && !a->blocked) { strlcpy(out, a->reg, len); return; }
    }
    strlcpy(out, c[0] ? c : "Plane", len);
}

/* --- Aircraft types -----------------------------------------------------------------
 * adsb.fi sends the ICAO type code ("A388", "B38M"); these are the names
 * people know them by. Anything else shows its code as it is.            */
static const struct { char code[5]; const char *name; } TYPES[] = {
    { "A318", "A318" }, { "A319", "A319" }, { "A320", "A320" }, { "A321", "A321" },
    { "A19N", "A319neo" }, { "A20N", "A320neo" }, { "A21N", "A321neo" }, { "BCS1", "A220" }, { "BCS3", "A220" },
    { "A306", "A300" }, { "A310", "A310" }, { "A332", "A330" }, { "A333", "A330" }, { "A338", "A330neo" },
    { "A339", "A330neo" }, { "A342", "A340" }, { "A343", "A340" }, { "A346", "A340" }, { "A359", "A350" },
    { "A35K", "A350-1000" }, { "A388", "A380" }, { "A400", "A400M" },
    { "B736", "737" }, { "B737", "737" }, { "B738", "737-800" }, { "B739", "737-900" }, { "B37M", "737 MAX 7" },
    { "B38M", "737 MAX 8" }, { "B39M", "737 MAX 9" }, { "B3XM", "737 MAX 10" }, { "B752", "757" }, { "B753", "757" },
    { "B762", "767" }, { "B763", "767" }, { "B764", "767" }, { "B772", "777" }, { "B77L", "777" }, { "B773", "777" },
    { "B77W", "777" }, { "B778", "777X" }, { "B779", "777X" }, { "B744", "747" }, { "B748", "747-8" },
    { "B788", "787" }, { "B789", "787" }, { "B78X", "787" },
    { "E170", "E170" }, { "E75L", "E175" }, { "E75S", "E175" }, { "E190", "E190" }, { "E195", "E195" },
    { "E290", "E190-E2" }, { "E295", "E195-E2" }, { "E145", "ERJ 145" }, { "E135", "ERJ 135" },
    { "AT43", "ATR 42" }, { "AT45", "ATR 42" }, { "AT46", "ATR 42" }, { "AT72", "ATR 72" }, { "AT75", "ATR 72" },
    { "AT76", "ATR 72" }, { "DH8A", "Dash 8" }, { "DH8C", "Dash 8" }, { "DH8D", "Dash 8 Q400" }, { "SF34", "Saab 340" },
    { "SB20", "Saab 2000" }, { "D328", "Dornier 328" }, { "J328", "Dornier 328" }, { "CRJ2", "CRJ200" },
    { "CRJ7", "CRJ700" }, { "CRJ9", "CRJ900" }, { "CRJX", "CRJ1000" }, { "BN2P", "Islander" }, { "DHC6", "Twin Otter" },
    { "C25A", "Citation" }, { "C25B", "Citation" }, { "C25C", "Citation" }, { "C525", "Citation" }, { "C510", "Citation Mustang" },
    { "C560", "Citation" }, { "C56X", "Citation Excel" }, { "C680", "Citation" }, { "C68A", "Citation Latitude" },
    { "C700", "Citation Longitude" }, { "E50P", "Phenom 100" }, { "E55P", "Phenom 300" }, { "CL30", "Challenger" },
    { "CL35", "Challenger" }, { "CL60", "Challenger" }, { "GLEX", "Global Express" }, { "GL5T", "Global 5000" },
    { "GL7T", "Global 7500" }, { "GLF4", "Gulfstream" }, { "GLF5", "Gulfstream" }, { "GLF6", "Gulfstream" },
    { "F2TH", "Falcon 2000" }, { "FA7X", "Falcon 7X" }, { "FA8X", "Falcon 8X" }, { "LJ45", "Learjet" }, { "LJ75", "Learjet" },
    { "PC12", "PC-12" }, { "PC24", "PC-24" }, { "BE20", "King Air" }, { "B350", "King Air" }, { "BE9L", "King Air" },
    { "TBM9", "TBM 900" }, { "TBM8", "TBM 850" }, { "P28A", "PA-28" }, { "P28B", "PA-28" }, { "P28R", "PA-28" },
    { "PA34", "Seneca" }, { "PA44", "Seminole" }, { "PA46", "Malibu" }, { "C150", "Cessna 150" }, { "C152", "Cessna 152" },
    { "C172", "Cessna 172" }, { "C177", "Cardinal" }, { "C182", "Cessna 182" }, { "C206", "Cessna 206" },
    { "C208", "Caravan" }, { "C310", "Cessna 310" }, { "SR20", "SR20" }, { "SR22", "SR22" }, { "DA40", "DA40" },
    { "DA42", "DA42" }, { "DA62", "DA62" }, { "DR40", "Robin DR400" }, { "TB20", "Trinidad" }, { "RV7", "RV-7" },
    { "RV8", "RV-8" }, { "RV9", "RV-9" }, { "R22", "R22" }, { "R44", "R44" }, { "R66", "R66" }, { "EC35", "H135" },
    { "EC45", "H145" }, { "EC30", "H130" }, { "AS50", "Squirrel" }, { "AS65", "Dauphin" }, { "A109", "AW109" },
    { "A139", "AW139" }, { "A169", "AW169" }, { "A189", "AW189" }, { "S92", "S-92" }, { "EH10", "Merlin" },
    { "H47", "Chinook" }, { "C30J", "Hercules" }, { "C130", "Hercules" }, { "C17", "C-17" }, { "K35R", "KC-135" },
    { "P8", "Poseidon" }, { "EUFI", "Typhoon" }, { "F35", "F-35" }, { "HAWK", "Hawk" },
};

void plane_type(const aircraft_t *a, char *out, size_t len)
{
    for (size_t i = 0; a->type[0] && i < sizeof(TYPES) / sizeof(TYPES[0]); i++) {
        if (strcmp(a->type, TYPES[i].code) == 0) { strlcpy(out, TYPES[i].name, len); return; }
    }
    strlcpy(out, a->type, len);
}

/* --- The side of the window ------------------------------------------------------- */
void planes_build(lv_obj_t *win)
{
    lv_obj_t *side = plain(win, SIDE_X, 0, WIN_W - SIDE_X, SCREEN_H);
    lv_obj_t *where = text_at(side, 0, 8, WIN_W - SIDE_X, FONT_BIG, C_TEXT);
    lv_label_set_text(where, "Planes near\nBirmingham\nAirport");
    count_label = text_at(side, 0, 160, WIN_W - SIDE_X, FONT_HUGE, lv_palette_lighten(LV_PALETTE_GREEN, 2));
    count_word = text_at(side, 0, 214, WIN_W - SIDE_X, FONT_BIG, C_TEXT);
    reach_label = text_at(side, 0, 270, WIN_W - SIDE_X, FONT_PANE, C_SOFT);
    note_label = text_at(side, 0, 330, WIN_W - SIDE_X, FONT_PANE, lv_palette_main(LV_PALETTE_AMBER));
    lv_obj_t *zoom = big_button(win, "Zoom", FONT_BIG, lv_color_hex(0x37474f), ZOOM_W, ZOOM_H, zoom_cb, NULL);
    lv_obj_set_pos(zoom, SIDE_X, SCREEN_H - ZOOM_H - 8);   /* left edge as the side's text; room to press down */
}

static void side_show(void)
{
    char buf[48];
    unsigned age = last_data_us ? (unsigned)((esp_timer_get_time() - last_data_us) / 1000000) : 0;
    bool online = net_events && (xEventGroupGetBits(net_events) & NET_ONLINE);
    unsigned nm = RANGES_NM[range_idx], in = 0;
    for (size_t i = 0; i < traffic_n; i++) if (!traffic[i].on_ground && traffic[i].dist_nm <= nm) in++;
    if (last_data_us == 0) {
        set_text(count_label, "");
        set_text(count_word, "");
    } else {
        snprintf(buf, sizeof(buf), "%u", in);
        set_text(count_label, buf);
        set_text(count_word, in == 1 ? "plane\nflying" : "planes\nflying");
    }
    snprintf(buf, sizeof(buf), "within\n%u miles", (unsigned)lroundf(nm * 1.15078f));
    set_text(reach_label, buf);
    const char *note = "";
    if (!online) note = "Waiting for the internet";
    else if (last_data_us == 0) note = "Looking for planes...";
    else if (age > STALE_S) note = "Waiting for news of the planes";
    set_text(note_label, note);
}

/* Called by the adsb task: where to look. */
void adsb_where(double *lat, double *lon, unsigned *range_nm)
{
    *lat = centre->lat;
    *lon = centre->lon;
    *range_nm = RANGES_NM[range_idx];
}

/* --- Live traffic (1.0, ticket 12) ----------------------------------------------------
 * adsb.c posts finished batches to adsb_queue; each replaces the table.    */
void adsb_timer_cb(lv_timer_t *t)
{
    static int ticks;
    adsb_batch_t *b;
    if (xQueueReceive(adsb_queue, &b, 0) != pdTRUE) {
        unsigned age = last_data_us ? (unsigned)((esp_timer_get_time() - last_data_us) / 1000000) : 0;
        if (age > DROP_S && traffic_n > 0) {               /* too old to trust: clear */
            traffic_n = 0;
            blips_place();
        }
        if (++ticks >= 5) { ticks = 0; side_show(); }      /* once a second */
        return;
    }
    last_data_us = esp_timer_get_time();
    batches++;
    memcpy(traffic, b->ac, b->n * sizeof(aircraft_t));
    traffic_n = b->n;
    free(b);
    traffic_compute_geometry(traffic, traffic_n, centre->lat, centre->lon);
    traffic_sort(traffic, traffic_n);
    fix_us = last_data_us;
    blips_assign();
    trails_update(last_data_us);
    side_show();
}

/* --- The feeds, for the board's vitals (/health) ----------------------------------- */
void status_vitals(vitals_t *v)
{
    int64_t now = esp_timer_get_time();
    v->n_feeds = 0;
    vitals_feed_t *f = &v->feeds[v->n_feeds++];
    unsigned age = last_data_us ? (unsigned)((now - last_data_us) / 1000000) : 0;
    *f = (vitals_feed_t){ .name = "Planes (adsb.fi)", .ok = batches, .age_s = last_data_us ? (int32_t)age : -1,
                          .state = last_data_us == 0 ? "waiting" : age > STALE_S ? "stale" : "live" };

    static forecast_t fc;                                    /* static: 300 bytes off the stack */
    forecast_get(&fc);
    forecast_stats_t fs;
    forecast_stats(&fs);
    f = &v->feeds[v->n_feeds++];
    *f = (vitals_feed_t){ .name = "Forecast (Open-Meteo)", .ok = fs.asked - fs.failed, .failed = fs.failed,
                          .age_s = fc.have ? (int32_t)((now - fc.fetched_us) / 1000000) : -1,
                          .state = fc.have ? "ok" : "waiting" };

    gary_stats_t gs;
    gary_stats(&gs);
    static char ogn_state[48];                     /* read by /health later: kept */
    if (gs.ddb_ok < 0 && gs.ddb_listed == 0) snprintf(ogn_state, sizeof(ogn_state), "DDB not asked yet");
    else if (gs.ddb_tracked == 0) snprintf(ogn_state, sizeof(ogn_state), "DDB: %u trackers, none may be shown", gs.ddb_listed);
    else snprintf(ogn_state, sizeof(ogn_state), "%s, %u of %u trackers",
                  gs.ogn_connected ? "connected" : "not connected", gs.ddb_tracked, gs.ddb_listed);
    f = &v->feeds[v->n_feeds++];
    *f = (vitals_feed_t){ .name = "Gary: OGN (N177RF)", .ok = gs.ogn_fixes, .age_s = -1, .state = ogn_state };
    f = &v->feeds[v->n_feeds++];
    *f = (vitals_feed_t){ .name = "Gary: adsb.fi (both)", .ok = gs.adsb_fixes, .age_s = -1,
                          .state = gs.adsb_asked ? "asked every 30 s" : "not asked yet" };
    (void)TAG;
}
