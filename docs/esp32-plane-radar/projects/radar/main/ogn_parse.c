/*
 * ESP32 Plane Radar · ogn_parse.c. Ticket 17 (GJA-1024).
 * Written without regular expressions: a small cursor walks the line.
 */
#include "ogn_parse.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static void copy_until(char *dst, size_t size, const char *src, const char *end)
{
    size_t n = 0;
    while (src < end && n + 1 < size) dst[n++] = *src++;
    dst[n] = '\0';
}

/* n digits at p -> value; false if any is not a digit. */
static bool digits(const char *p, int n, long *v)
{
    *v = 0;
    for (int i = 0; i < n; i++) {
        if (!isdigit((unsigned char)p[i])) return false;
        *v = *v * 10 + (p[i] - '0');
    }
    return true;
}

/* "ddmm.mm" (lat, dd=2) or "dddmm.mm" (lon, dd=3) -> degrees and minutes*100 */
static bool coord(const char *p, int dd, long *deg, long *min100)
{
    long whole;
    if (!digits(p, dd, deg) || !digits(p + dd, 2, &whole) || p[dd + 2] != '.' || !digits(p + dd + 3, 2, min100)) return false;
    *min100 += whole * 100;
    return true;
}

static bool hexn(const char *p, int n)
{
    for (int i = 0; i < n; i++) if (!isxdigit((unsigned char)p[i]) || islower((unsigned char)p[i])) return false;
    return true;
}

/* Find " word" in the comment part: returns a pointer just after the space. */
static const char *field(const char *s, const char *prefix)
{
    size_t n = strlen(prefix);
    for (const char *p = s; (p = strchr(p, ' ')) != NULL; p++) {
        if (strncmp(p + 1, prefix, n) == 0) return p + 1;
    }
    return NULL;
}

ogn_kind_t ogn_parse_line(const char *line, ogn_beacon_t *out)
{
    memset(out, 0, sizeof(*out));
    if (line[0] == '#') return out->kind = OGN_SERVER;
    const char *gt = strchr(line, '>'), *colon = strchr(line, ':');
    if (!gt || !colon || gt > colon) return out->kind = OGN_OTHER;
    copy_until(out->name, sizeof(out->name), line, gt);
    const char *comma = gt + 1;
    while (comma < colon && *comma != ',') comma++;
    copy_until(out->tocall, sizeof(out->tocall), gt + 1, comma);

    /* The path: receivers have "TCPIP*"; aircraft have "qAS,<receiver>". */
    bool receiver = false;
    for (const char *p = comma; p < colon; ) {
        const char *q = p + 1, *e = q;
        while (e < colon && *e != ',') e++;
        if (e - q == 6 && strncmp(q, "TCPIP*", 6) == 0) receiver = true;
        if (e - q >= 2 && q[0] == 'q' && q[1] == 'A' && e < colon) {     /* the next item is the receiver */
            const char *r = e + 1, *re = r;
            while (re < colon && *re != ',') re++;
            copy_until(out->receiver, sizeof(out->receiver), r, re);
        }
        p = e;
    }
    const char *b = colon + 1;
    if (receiver && b[0] == '>') return out->kind = OGN_RECEIVER_STATUS;

    /* A receiver line we can't read as a position (e.g. a weather station) is
     * still from a receiver: call it status, like ogn.mjs does. */
    ogn_kind_t fail = receiver ? OGN_RECEIVER_STATUS : OGN_OTHER;

    /* Position: /hhmmssh ddmm.mmN S dddmm.mmE S [ccc/sss] /A=aaaaaa */
    long hms, latd, latm, lond, lonm, crs = 0, spd = 0, alt;
    if ((b[0] != '/' && b[0] != '@') || !digits(b + 1, 6, &hms) || b[7] != 'h') return out->kind = fail;
    const char *p = b + 8;
    if (!coord(p, 2, &latd, &latm) || (p[7] != 'N' && p[7] != 'S')) return out->kind = fail;
    char ns = p[7];
    if (p[8] == '\0') return out->kind = fail;              /* cut off: never step past the end */
    p += 9;                                                  /* + symbol-table character */
    if (!coord(p, 3, &lond, &lonm) || (p[8] != 'E' && p[8] != 'W')) return out->kind = fail;
    char ew = p[8];
    if (p[9] == '\0') return out->kind = fail;
    p += 10;                                                 /* + symbol character */
    if (digits(p, 3, &crs) && p[3] == '/' && digits(p + 4, 3, &spd)) {   /* each check stops at the end */
        out->has_course = true;
        p += 7;
    }
    if (strncmp(p, "/A=", 3) != 0) return out->kind = fail;
    p += 3;
    bool neg = *p == '-';
    if (!digits(p + neg, 6 - neg, &alt)) return out->kind = fail;
    const char *rest = p + 6;

    /* !Wab!: one more digit of minutes for each */
    int wa = 0, wb = 0;
    const char *w = strstr(rest, "!W");
    if (w && isdigit((unsigned char)w[2]) && isdigit((unsigned char)w[3]) && w[4] == '!') {
        wa = w[2] - '0';
        wb = w[3] - '0';
    }
    out->lat = (latd + (latm / 100.0 + wa / 1000.0) / 60.0) * (ns == 'S' ? -1 : 1);
    out->lon = (lond + (lonm / 100.0 + wb / 1000.0) / 60.0) * (ew == 'W' ? -1 : 1);
    out->alt_ft = neg ? -(int32_t)alt : (int32_t)alt;
    out->hhmmss = (uint32_t)hms;
    out->track_deg = out->has_course ? (uint16_t)crs : 0;
    out->speed_kt = out->has_course ? (uint16_t)spd : 0;
    if (receiver) return out->kind = OGN_RECEIVER;          /* a receiver's own position */

    /* id: "idXXYYYYYY" (8 flag bits) or Naviter "idXXXXYYYYYY" (16 flag bits) */
    const char *id = field(rest, "id");
    if (id) {
        id += 2;
        size_t n = 0;
        while (isxdigit((unsigned char)id[n])) n++;
        if (n == 10 && hexn(id, 10)) {
            unsigned f = (unsigned)strtoul((char[5]){ id[0], id[1], id[2], id[3], 0 }, NULL, 16);
            out->stealth = f & 0x8000;
            out->notrack = f & 0x4000;
            out->type = (f >> 10) & 0xF;
            out->addr_type = ((f >> 4) & 0x3F) > 3 ? 3 : (f >> 4) & 0x3F;
            copy_until(out->address, sizeof(out->address), id + 4, id + 10);
            out->has_id = true;
        } else if (n == 8 && hexn(id, 8)) {
            unsigned f = (unsigned)strtoul((char[3]){ id[0], id[1], 0 }, NULL, 16);
            out->stealth = f & 0x80;
            out->notrack = f & 0x40;
            out->type = (f >> 2) & 0xF;
            out->addr_type = f & 3;
            copy_until(out->address, sizeof(out->address), id + 2, id + 8);
            out->has_id = true;
        }
    }
    const char *c;
    for (const char *s = rest; (s = strchr(s, ' ')) != NULL; s++) {   /* "+040fpm", "-1.5rot" */
        const char *e = s + 1;
        if (*e != '+' && *e != '-') continue;
        char *end;
        double v = strtod(e, &end);
        if (strncmp(end, "fpm", 3) == 0 && (end[3] == ' ' || end[3] == '\0')) out->climb_fpm = (int16_t)v;
        if (strncmp(end, "rot", 3) == 0 && (end[3] == ' ' || end[3] == '\0')) out->turn_rot = (float)v;
    }
    for (const char *s = rest; (s = strchr(s, ' ')) != NULL; s++) {   /* "A3:EZY64VV" (OGADSB) */
        if (s[1] == 'A' && isdigit((unsigned char)s[2]) && s[3] == ':') {
            c = s + 4;
            const char *e = c;
            while (*e && *e != ' ') e++;
            copy_until(out->callsign, sizeof(out->callsign), c, e);
            break;
        }
    }
    return out->kind = OGN_AIRCRAFT;
}

const char *ogn_type_name(uint8_t t)
{
    switch (t) {
    case OGN_TYPE_GLIDER:     return "Glider";
    case OGN_TYPE_TOW:        return "Tug";
    case OGN_TYPE_HELICOPTER: return "Heli";
    case OGN_TYPE_POWERED:    return "Powered";
    case OGN_TYPE_JET:        return "Jet";
    default:                  return "Aircraft";
    }
}

static void put(char *dst, size_t len, const char *src)
{
    size_t i = 0;
    for (; src[i] && i + 1 < len; i++) dst[i] = src[i];
    if (len) dst[i] = '\0';
}

bool ogn_present(const ogn_beacon_t *b, const ogn_identity_t *id, char *label, size_t len, bool *named)
{
    *named = false;
    if (b->notrack || b->stealth) return false;
    if (strcmp(b->tocall, "OGADSB") == 0) {               /* ordinary ADS-B: public */
        put(label, len, b->callsign[0] ? b->callsign : b->address);
        *named = true;
        return true;
    }
    if (id->state == OGN_ID_UNKNOWN) return false;           /* not until the DDB has answered */
    if (id->state == OGN_ID_LISTED && !id->tracked) return false;   /* "don't track me" */
    if (id->state == OGN_ID_LISTED && id->identified) {
        put(label, len, id->cn[0] ? id->cn : id->registration[0] ? id->registration : b->address);
        *named = true;
        return true;
    }
    put(label, len, ogn_type_name(b->type));                 /* shown, but not named */
    return true;
}
