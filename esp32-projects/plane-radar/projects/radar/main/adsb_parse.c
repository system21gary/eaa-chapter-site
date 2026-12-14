/*
 * ESP32 Plane Radar · adsb_parse.c. Ticket 12 (GJA-1019).
 * The same rules as parseAircraft() in projects/adsb-desktop/adsb.mjs.
 */
#include "adsb_parse.h"

#include <string.h>

#include "cJSON.h"

#define DBFLAG_PIA  4
#define DBFLAG_LADD 8

/* Copy text into a fixed-size array, cutting it short if it's too long and
 * always ending with '\0'. (A plain strcpy here could overrun the array.) */
static void copy_text(char *dst, size_t size, const char *src)
{
    size_t n = strlen(src);
    if (n >= size) n = size - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* Copy a JSON string field (if present) into a fixed-size char array. */
static void copy_str(char *dst, size_t size, const cJSON *obj, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    copy_text(dst, size, cJSON_IsString(v) ? v->valuestring : "");
}

static double num(const cJSON *obj, const char *key, double fallback)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsNumber(v) ? v->valuedouble : fallback;
}

/* "EZY12AB " -> "EZY12AB": callsigns come padded with spaces. */
static void trim_right(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && s[n - 1] == ' ') s[--n] = '\0';
}

int adsb_parse(const char *json, size_t len, aircraft_t *out, size_t max, adsb_stats_t *stats)
{
    adsb_stats_t st = { 0 };
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (root == NULL) return -1;

    const cJSON *now = cJSON_GetObjectItemCaseSensitive(root, "now");
    if (cJSON_IsNumber(now)) st.now_ms = (int64_t)now->valuedouble;

    size_t n = 0;
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(root, "ac");
    const cJSON *a;
    cJSON_ArrayForEach(a, list) {
        st.records++;
        const cJSON *lat = cJSON_GetObjectItemCaseSensitive(a, "lat");
        const cJSON *lon = cJSON_GetObjectItemCaseSensitive(a, "lon");
        if (!cJSON_IsNumber(lat) || !cJSON_IsNumber(lon)) { st.no_position++; continue; }
        if (n >= max) { st.dropped++; continue; }

        aircraft_t *ac = &out[n++];
        memset(ac, 0, sizeof(*ac));
        copy_str(ac->hex, sizeof(ac->hex), a, "hex");
        char flight[16], reg[16];
        copy_str(flight, sizeof(flight), a, "flight");
        trim_right(flight);
        copy_str(reg, sizeof(reg), a, "r");
        copy_str(ac->type, sizeof(ac->type), a, "t");
        copy_str(ac->squawk, sizeof(ac->squawk), a, "squawk");
        ac->lat = lat->valuedouble;
        ac->lon = lon->valuedouble;

        const cJSON *alt = cJSON_GetObjectItemCaseSensitive(a, "alt_baro");
        if (cJSON_IsString(alt) && strcmp(alt->valuestring, "ground") == 0) {
            ac->on_ground = true;                       /* GOTCHA: "ground" is a string */
            ac->alt_ft = 0;
        } else {
            ac->alt_ft = (int32_t)(cJSON_IsNumber(alt) ? alt->valuedouble : num(a, "alt_geom", 0));
        }
        ac->gs_kt = (uint16_t)(num(a, "gs", 0) + 0.5);
        ac->track_deg = (uint16_t)((int)(num(a, "track", 0) + 0.5) % 360);
        ac->vrate_fpm = (int16_t)num(a, "baro_rate", num(a, "geom_rate", 0));

        /* Privacy: never show a blocked aircraft's registration, not even
         * when its callsign IS the registration ("N12345").              */
        ac->blocked = ((int)num(a, "dbFlags", 0) & (DBFLAG_PIA | DBFLAG_LADD)) != 0;
        ac->pos_age_s = (float)num(a, "seen_pos", 0);      /* seconds; ticket 13 uses it */
        copy_str(ac->desc, sizeof(ac->desc), a, "desc");    /* "BOEING 737-800"; ticket 14 */
        ac->source = AC_SOURCE_ADSB;                          /* ticket 17 */
        char cat[4];                                          /* ADS-B emitter category ... */
        copy_str(cat, sizeof(cat), a, "category");
        ac->category = !strcmp(cat, "B1") ? 1 : !strcmp(cat, "A7") ? 3 : !strcmp(cat, "B2") ? 11 : !strcmp(cat, "B6") ? 13
                     : (!strcmp(cat, "A1") || !strcmp(cat, "A2")) ? 8 : (cat[0] == 'A' && cat[1] >= '3' && cat[1] <= '6') ? 9 : 0;
                                                              /* ... as FLARM's numbers: B1 glider, A7 helicopter */
        if (ac->blocked) {
            st.blocked++;
            copy_text(ac->reg, sizeof(ac->reg), "Blocked");
            copy_text(ac->callsign, sizeof(ac->callsign),
                      flight[0] && strcmp(flight, reg) != 0 ? flight : "Blocked");
        } else {
            copy_text(ac->reg, sizeof(ac->reg), reg);
            copy_text(ac->callsign, sizeof(ac->callsign), flight[0] ? flight : reg[0] ? reg : ac->hex);
        }
    }
    cJSON_Delete(root);                                 /* free the whole tree at once */
    if (stats) *stats = st;
    return (int)n;
}
