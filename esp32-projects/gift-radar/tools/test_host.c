/*
 * Mom's Radar · tools/test_host.c: the pure-C parts, tested on a PC.
 *   sh tools/test_host.sh
 * forecast_parse.c with a real Open-Meteo answer (fixtures/), the words;
 * gary_track.c with made-up flights; ogn_parse.c with a line like
 * N177RF's tracker would send; map.c with places Gary flies over.
 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "forecast.h"
#include "gary_track.h"
#include "map_data.h"
#include "ogn_parse.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END);
    *len = (size_t)ftell(f);
    rewind(f);
    char *b = malloc(*len + 1);
    *len = fread(b, 1, *len, f);
    b[*len] = 0;
    fclose(f);
    return b;
}

static void test_forecast(const char *dir)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/open-meteo-solihull.json", dir);
    size_t len;
    char *j = slurp(path, &len);
    forecast_t f;
    CHECK(forecast_parse(j, len, &f));
    CHECK(f.have && f.n_days == 4);
    CHECK(f.day[0].year >= 2026 && f.day[0].month >= 1 && f.day[0].mday >= 1);
    CHECK(f.day[0].t_max >= f.day[0].t_min);
    printf("forecast: now %d C (feels %d), code %d \"%s\", wind %d mph (%s)\n", f.temp, f.feels, f.code,
           fc_words(f.code, f.is_day), f.wind_mph, fc_wind_words(f.wind_mph, f.gust_mph));
    for (int i = 0; i < f.n_days; i++)
        printf("  %04d-%02d-%02d  %-14s %3d / %3d  rain %3d%% %-13s wind %d mph\n", f.day[i].year, f.day[i].month,
               f.day[i].mday, fc_words(f.day[i].code, true), f.day[i].t_max, f.day[i].t_min, f.day[i].rain_pct,
               fc_rain_words(f.day[i].rain_pct), f.day[i].wind_mph);
    free(j);
    CHECK(!forecast_parse("{}", 2, &f));
    CHECK(!forecast_parse("not json", 8, &f));
    const char *cut = "{\"current\":{\"temperature_2m\":5.4,\"weather_code\":61},\"daily\":{\"time\":[\"2026-12-24\"],"
                      "\"weather_code\":[null],\"temperature_2m_max\":[6],\"temperature_2m_min\":[1]}}";
    CHECK(!forecast_parse(cut, strlen(cut), &f));          /* the model ran out on day 1: nothing to show */
    CHECK(strcmp(fc_words(0, true), "Sunny") == 0 && strcmp(fc_words(0, false), "Clear") == 0);
    CHECK(fc_icon(63, true) == FC_RAIN && fc_icon(73, true) == FC_SNOW && fc_icon(95, true) == FC_THUNDER);
    CHECK(strcmp(fc_wind_words(2, 5), "Calm") == 0 && strcmp(fc_wind_words(20, 30), "Windy") == 0);
    CHECK(strcmp(fc_wind_words(10, 55), "Gales") == 0);
    CHECK(strcmp(fc_rain_words(10), "Dry") == 0 && strcmp(fc_rain_words(85), "Rain expected") == 0);
}

static gt_fix_t fix(uint32_t t, double lat, double lon, int alt, int kt, bool ground)
{
    gt_fix_t x = { .t = t, .lat = lat, .lon = lon, .alt_ft = alt, .gs_kt = (uint16_t)kt, .on_ground = ground };
    return x;
}

static void test_track(void)
{
    static gt_flight_t f;
    memset(&f, 0, sizeof(f));
    uint32_t t0 = 1797300000;
    gt_fix_t g = fix(t0, 43.05, -73.86, 300, 5, true);
    CHECK(gt_feed(&f, &g) == GT_NOTHING);                  /* on the ground, before: nothing */
    CHECK(f.start == 0 && !gt_live(&f, t0));
    g = fix(t0 + 30, 43.05, -73.86, 400, 55, false);
    CHECK(gt_feed(&f, &g) == GT_NEW);                      /* off it goes */
    CHECK(gt_live(&f, t0 + 30));
    for (int k = 2; k < 600; k++) {                        /* 5 hours, every 30 s */
        g = fix(t0 + 30 * k, 43.05 + k * 0.001, -73.86, 3000, 60, false);
        CHECK(gt_feed(&f, &g) == GT_MORE);
    }
    CHECK(f.n <= GT_POINTS && f.n > GT_POINTS / 2 - 2);
    CHECK(f.pts[0].dt_s == 0);                             /* the start kept after halving */
    double la, lo; int32_t al;
    CHECK(gt_last(&f, &la, &lo, &al) && fabs(la - (43.05 + 599 * 0.001)) < 1e-4);
    printf("track: 5 h at 30 s -> %u points, max %d ft\n", f.n, (int)f.max_alt_ft);
    uint32_t t1 = t0 + 30 * 600;
    for (int k = 0; k < 8; k++) {                          /* lands, rolls to a stop over 4 minutes */
        g = fix(t1 + 30 * k, 43.65, -73.86, 300, k < 2 ? 20 : 0, true);
        gt_feed(&f, &g);
    }
    CHECK(f.over && !gt_live(&f, t1 + 240));
    g = fix(t1 + 400, 43.65, -73.86, 300, 0, true);
    CHECK(gt_feed(&f, &g) == GT_NOTHING);                  /* parked: the flight stays as it was */
    uint32_t dur = f.end - f.start;
    CHECK(dur > 5 * 3600 - 60 && dur < 5 * 3600 + 300);
    g = fix(t1 + 7200, 43.05, -73.86, 800, 70, false);
    CHECK(gt_feed(&f, &g) == GT_NEW && f.n == 1);          /* the next flight replaces it */

    memset(&f, 0, sizeof(f));                              /* heard, then lost: over after 30 min */
    g = fix(t0, 43.0, -73.8, 2000, 50, false);
    gt_feed(&f, &g);
    CHECK(gt_live(&f, t0 + 300));
    CHECK(!gt_live(&f, t0 + 700));                         /* nothing for over 10 min: not "flying now" */
    CHECK(!f.over);
    CHECK(!gt_live(&f, t0 + 1900) && f.over);
    g = fix(t0 - 100, 43.0, -73.8, 2000, 50, false);
    CHECK(gt_feed(&f, &g) == GT_NOTHING);                  /* older than the flight's last: ignored */
}

static void test_ogn(void)
{
    /* As N177RF's OGN tracker would send it: type 1 (glider), address type 3 (OGN). */
    const char *line = "OGN830C7C>OGNTRK,qAS,KSARATO:/174548h4303.07N/07351.67W'086/055/A=003200 !W52! id07830C7C +200fpm";
    ogn_beacon_t b;
    CHECK(ogn_parse_line(line, &b) == OGN_AIRCRAFT);
    CHECK(b.has_id && strcmp(b.address, "830C7C") == 0 && b.type == 1 && b.addr_type == 3);
    CHECK(!b.notrack && !b.stealth && b.speed_kt == 55 && b.alt_ft == 3200);
    printf("ogn: %s at %.4f %.4f, %d ft, %u kt\n", b.address, b.lat, b.lon, (int)b.alt_ft, b.speed_kt);
    const char *hidden = "OGN830C7C>OGNTRK,qAS,KSARATO:/174548h4303.07N/07351.67W'086/055/A=003200 !W52! id47830C7C +200fpm";
    CHECK(ogn_parse_line(hidden, &b) == OGN_AIRCRAFT && b.notrack);   /* no-tracking bit: gary.c ignores it */
}

static void test_map(void)
{
    const map_region_t *r = map_region_at(43.0513, -73.8612);   /* 5B2, Saratoga County */
    CHECK(r && strcmp(r->code, "NY") == 0 && strcmp(r->name, "New York") == 0);
    r = map_region_at(42.88, -73.19);                           /* Bennington */
    CHECK(r && strcmp(r->code, "VT") == 0);
    r = map_region_at(42.45, -73.25);                           /* Pittsfield */
    CHECK(r && strcmp(r->code, "MA") == 0);
    r = map_region_at(45.50, -73.57);                           /* Montreal */
    CHECK(r && strcmp(r->code, "QC") == 0);
    CHECK(map_region_at(40.0, -60.0) == NULL);                  /* the Atlantic */
    CHECK(map_region_at(52.41, -1.78) == NULL);                 /* Solihull: not on this map */
    CHECK(MAP_CITY_COUNT > 100 && strcmp(MAP_CITIES[0].name, "New York") == 0);
    printf("map: 5B2 is in %s; %u cities, %u states and provinces\n",
           map_region_at(43.0513, -73.8612)->name, (unsigned)MAP_CITY_COUNT, (unsigned)MAP_REGION_COUNT);
}

int main(int argc, char **argv)
{
    test_forecast(argc > 1 ? argv[1] : "tools/fixtures");
    test_track();
    test_ogn();
    test_map();
    printf(fails ? "%d FAILED\n" : "All passed\n", fails);
    return fails != 0;
}
