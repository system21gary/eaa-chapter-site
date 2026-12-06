/*
 * ESP32 Plane Radar · route_info.c. Tickets 14 and 21 (GJA-1021, GJA-1028).
 */
#include "route_info.h"

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "cJSON.h"

#define DEG2RAD  (M_PI / 180.0)
#define EARTH_NM 3440.065

bool route_callsign_ok(const char *cs)
{
    size_t n = strlen(cs);
    if (n < 4 || n > 8) return false;
    for (int i = 0; i < 3; i++) {
        if (!isupper((unsigned char)cs[i])) return false;
    }
    if (!isdigit((unsigned char)cs[3])) return false;
    for (size_t i = 4; i < n; i++) {
        if (!isupper((unsigned char)cs[i]) && !isdigit((unsigned char)cs[i])) return false;
    }
    return true;
}

/* UTF-8 accented letters to plain ASCII. Two tables, made from the Unicode
 * data: U+00C0..U+00FF (Latin-1: e, a, u with accents...) and U+0100..U+017F
 * (Latin Extended-A: Polish, Czech, Turkish, Romanian letters...).       */
static const char LATIN1[]  = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
static const char LATIN_A[] = "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiIiJjKkkLlLlLlLlLlNnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";

void route_short_name(const char *name, char *out, size_t len)
{
    char plain[96];
    size_t n = 0;
    const unsigned char *s = (const unsigned char *)name;
    int depth = 0;                                     /* inside (brackets) */
    while (*s && n + 1 < sizeof(plain)) {
        unsigned cp;
        int used;
        if (s[0] < 0x80)                                 { cp = s[0]; used = 1; }
        else if ((s[0] & 0xE0) == 0xC0 && s[1])          { cp = ((s[0] & 0x1F) << 6) | (s[1] & 0x3F); used = 2; }
        else if ((s[0] & 0xF0) == 0xE0 && s[1] && s[2])  { cp = ((s[0] & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F); used = 3; }
        else                                             { cp = '?'; used = 1; }
        s += used;
        char c;
        if (cp < 0x80)                       c = (char)cp;
        else if (cp >= 0xC0 && cp <= 0xFF)   c = LATIN1[cp - 0xC0];
        else if (cp >= 0x100 && cp <= 0x17F) c = LATIN_A[cp - 0x100];
        else if (cp == 0x2013 || cp == 0x2014) c = '-';      /* en and em dashes */
        else if (cp == 0x2018 || cp == 0x2019) c = '\'';     /* curly quotes     */
        else                                 c = '?';
        if (c == '(') depth++;
        if (depth == 0) plain[n++] = c;
        if (c == ')' && depth > 0) depth--;
    }
    plain[n] = '\0';

    static const char *DROP[] = { " International Airport", " Intl Airport", " Airport", " International", " Int'l" };
    for (size_t k = 0; k < sizeof(DROP) / sizeof(DROP[0]); k++) {
        char *p;
        size_t dl = strlen(DROP[k]);
        while ((p = strstr(plain, DROP[k])) != NULL) memmove(p, p + dl, strlen(p + dl) + 1);
    }
    n = strlen(plain);
    while (n > 0 && plain[n - 1] == ' ') plain[--n] = '\0';   /* trailing spaces */

    size_t i = 0;
    for (; i + 1 < len && plain[i]; i++) out[i] = plain[i];
    if (len) out[i] = '\0';
}

static void copy_str(const cJSON *obj, const char *key, char *out, size_t len)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    out[0] = '\0';
    if (cJSON_IsString(v) && v->valuestring) {
        size_t i = 0;
        for (; i + 1 < len && v->valuestring[i]; i++) out[i] = v->valuestring[i];
        out[i] = '\0';
    }
}

static bool read_airport(const cJSON *obj, route_airport_t *a)
{
    if (!cJSON_IsObject(obj)) return false;
    const cJSON *lat = cJSON_GetObjectItemCaseSensitive(obj, "latitude");
    const cJSON *lon = cJSON_GetObjectItemCaseSensitive(obj, "longitude");
    if (!cJSON_IsNumber(lat) || !cJSON_IsNumber(lon)) return false;
    copy_str(obj, "icao", a->icao, sizeof(a->icao));
    copy_str(obj, "iata", a->iata, sizeof(a->iata));     /* null in JSON -> ""  */
    char name[96];
    copy_str(obj, "name", name, sizeof(name));
    route_short_name(name, a->name, sizeof(a->name));
    a->lat = (float)lat->valuedouble;
    a->lon = (float)lon->valuedouble;
    return a->icao[0] != '\0';
}

bool route_parse(const char *json, size_t len, route_t *out)
{
    cJSON *root = cJSON_ParseWithLength(json, len);
    bool ok = root != NULL
           && read_airport(cJSON_GetObjectItemCaseSensitive(root, "origin"), &out->from)
           && read_airport(cJSON_GetObjectItemCaseSensitive(root, "destination"), &out->to);
    if (ok) copy_str(root, "callsign", out->callsign, sizeof(out->callsign));
    out->found = ok;
    cJSON_Delete(root);                                   /* free the tree at once */
    return ok;
}

/* --- Ticket 21: adsbdb.com ---------------------------------------------------------
 * Same idea, other names: "icao_code" not "icao", the route one level down
 * in "response" > "flightroute", and the airline alongside it.             */
static bool read_airport_adsbdb(const cJSON *obj, route_airport_t *a)
{
    if (!cJSON_IsObject(obj)) return false;
    const cJSON *lat = cJSON_GetObjectItemCaseSensitive(obj, "latitude");
    const cJSON *lon = cJSON_GetObjectItemCaseSensitive(obj, "longitude");
    if (!cJSON_IsNumber(lat) || !cJSON_IsNumber(lon)) return false;
    copy_str(obj, "icao_code", a->icao, sizeof(a->icao));
    copy_str(obj, "iata_code", a->iata, sizeof(a->iata));
    char name[96];
    copy_str(obj, "name", name, sizeof(name));
    route_short_name(name, a->name, sizeof(a->name));
    a->lat = (float)lat->valuedouble;
    a->lon = (float)lon->valuedouble;
    return a->icao[0] != '\0';
}

static bool read_airline(const cJSON *obj, airline_t *al)
{
    memset(al, 0, sizeof(*al));
    if (!cJSON_IsObject(obj)) return false;
    char name[96], radio[48];
    copy_str(obj, "icao", al->icao, sizeof(al->icao));
    copy_str(obj, "name", name, sizeof(name));
    copy_str(obj, "callsign", radio, sizeof(radio));
    route_short_name(name, al->name, sizeof(al->name));        /* plain ASCII for the font */
    route_short_name(radio, al->radio, sizeof(al->radio));
    al->found = al->name[0] != '\0';
    return al->found;
}

bool route_parse_adsbdb(const char *json, size_t len, route_t *out, airline_t *airline)
{
    cJSON *root = cJSON_ParseWithLength(json, len);
    const cJSON *resp = root ? cJSON_GetObjectItemCaseSensitive(root, "response") : NULL;
    const cJSON *fr = cJSON_IsObject(resp) ? cJSON_GetObjectItemCaseSensitive(resp, "flightroute") : NULL;
    bool ok = cJSON_IsObject(fr)
           && read_airport_adsbdb(cJSON_GetObjectItemCaseSensitive(fr, "origin"), &out->from)
           && read_airport_adsbdb(cJSON_GetObjectItemCaseSensitive(fr, "destination"), &out->to);
    if (ok) copy_str(fr, "callsign", out->callsign, sizeof(out->callsign));
    out->found = ok;
    if (airline) {
        if (!cJSON_IsObject(fr) || !read_airline(cJSON_GetObjectItemCaseSensitive(fr, "airline"), airline))
            memset(airline, 0, sizeof(*airline));
    }
    cJSON_Delete(root);
    return ok;
}

bool airline_parse_adsbdb(const char *json, size_t len, airline_t *out)
{
    cJSON *root = cJSON_ParseWithLength(json, len);
    const cJSON *resp = root ? cJSON_GetObjectItemCaseSensitive(root, "response") : NULL;
    const cJSON *first = cJSON_IsArray(resp) ? cJSON_GetArrayItem(resp, 0) : resp;   /* a list of one */
    bool ok = read_airline(first, out);
    if (!ok) memset(out, 0, sizeof(*out));
    cJSON_Delete(root);
    return ok;
}

/* Great-circle distance (radians) and initial bearing (radians) from 1 to 2. */
static void gc(double lat1, double lon1, double lat2, double lon2, double *d, double *b)
{
    double p1 = lat1 * DEG2RAD, p2 = lat2 * DEG2RAD, dl = (lon2 - lon1) * DEG2RAD;
    double h = sin((p2 - p1) / 2) * sin((p2 - p1) / 2) + cos(p1) * cos(p2) * sin(dl / 2) * sin(dl / 2);
    *d = 2 * asin(sqrt(h));
    *b = atan2(sin(dl) * cos(p2), cos(p1) * sin(p2) - sin(p1) * cos(p2) * cos(dl));
}

/* The "cross-track" and "along-track" distances from navigation: how far
 * off the line you are, and how far along it.                            */
void route_offset(const route_t *r, double lat, double lon, float *off_line_nm, float *beyond_nm)
{
    double d13, b13, d12, b12;
    gc(r->from.lat, r->from.lon, lat, lon, &d13, &b13);              /* origin -> aircraft */
    gc(r->from.lat, r->from.lon, r->to.lat, r->to.lon, &d12, &b12);  /* origin -> destination */
    double xt = asin(sin(d13) * sin(b13 - b12));
    double c = cos(d13) / cos(xt);
    double at = acos(c > 1 ? 1 : c < -1 ? -1 : c);
    double turn = fmod(b13 - b12 + 3 * M_PI, 2 * M_PI) - M_PI;      /* -pi..pi */
    if (fabs(turn) > M_PI / 2) at = -at;                             /* behind the origin */
    double beyond = at < 0 ? -at : (at > d12 ? at - d12 : 0);
    *off_line_nm = (float)(fabs(xt) * EARTH_NM);
    *beyond_nm = (float)(beyond * EARTH_NM);
}

bool route_fits(const route_t *r, double lat, double lon)
{
    if (!r->found) return false;
    double d12, b12;
    gc(r->from.lat, r->from.lon, r->to.lat, r->to.lon, &d12, &b12);
    float length = (float)(d12 * EARTH_NM), off, beyond;
    route_offset(r, lat, lon, &off, &beyond);
    float allowed = length * 0.05f > 50.0f ? length * 0.05f : 50.0f;
    return off <= allowed && beyond <= 50.0f;
}
