/*
 * ESP32 Plane Radar · vitals.c: the board's own health as JSON (version 1.0).
 * See vitals.h. Example (shortened):
 *   {"v":"1.0","up":172800,"starts":41,"why":"","drops":2,"at":"EGBB",
 *    "now":{"m":2880,"r":92,"rl":71,"rb":60,"p":7400,"pl":7350,"s":-61},
 *    "feeds":[{"n":"adsb.fi","age":3,"ok":0,"bad":0,"st":"live"},...],
 *    "hist":[{"m":0,...},{"m":60,...},...]}
 */
#include "vitals.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct { char *p; size_t len, at; bool full; } out_t;

static void put(out_t *o, const char *fmt, ...)
{
    if (o->full) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(o->p + o->at, o->len - o->at, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= o->len - o->at) { o->full = true; return; }
    o->at += (size_t)n;
}

/* A JSON string: quotes, backslashes and control characters escaped; bytes
 * outside plain ASCII become '?' (names here are ASCII; never broken JSON). */
static void put_str(out_t *o, const char *s)
{
    put(o, "\"");
    for (; s && *s && !o->full; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') put(o, "\\%c", c);
        else if (c < 0x20) put(o, "\\u%04x", c);
        else if (c > 0x7e) put(o, "?");
        else put(o, "%c", c);
    }
    put(o, "\"");
}

static void put_sample(out_t *o, const vitals_sample_t *s)
{
    put(o, "{\"m\":%lu,\"r\":%u,\"rl\":%u,\"rb\":%u,\"p\":%u,\"pl\":%u,\"s\":%d}",
        (unsigned long)s->up_min, s->ram_kb, s->ram_low_kb, s->ram_big_kb,
        s->psram_kb, s->psram_low_kb, s->rssi);
}

size_t vitals_json(char *out, size_t len, const vitals_t *v)
{
    if (!out || len == 0) return 0;
    out_t o = { .p = out, .len = len };
    put(&o, "{\"v\":");
    put_str(&o, v->version);
    put(&o, ",\"up\":%lu,\"starts\":%lu,\"why\":", (unsigned long)v->up_s, (unsigned long)v->starts);
    put_str(&o, v->last_restart);
    put(&o, ",\"drops\":%lu,\"at\":", (unsigned long)v->wifi_drops);
    put_str(&o, v->place);
    put(&o, ",\"now\":");
    put_sample(&o, &v->now);
    put(&o, ",\"feeds\":[");
    for (size_t i = 0; i < v->n_feeds && i < VITALS_FEEDS; i++) {
        const vitals_feed_t *f = &v->feeds[i];
        put(&o, "%s{\"n\":", i ? "," : "");
        put_str(&o, f->name);
        put(&o, ",\"age\":%ld,\"ok\":%lu,\"bad\":%lu,\"st\":", (long)f->age_s, (unsigned long)f->ok, (unsigned long)f->failed);
        put_str(&o, f->state);
        put(&o, "}");
    }
    put(&o, "],\"hist\":[");
    for (size_t i = 0; v->hist && i < v->n_hist; i++) {
        if (i) put(&o, ",");
        put_sample(&o, &v->hist[i]);
    }
    put(&o, "]}");
    if (o.full) {
        if (len >= 3) strcpy(out, "{}");
        else out[0] = '\0';
        return 0;
    }
    return o.at;
}

void vitals_hist_add(vitals_hist_t *h, const vitals_sample_t *s)
{
    h->s[h->next] = *s;
    h->next = (h->next + 1) % VITALS_HOURS;
    if (h->n < VITALS_HOURS) h->n++;
}

size_t vitals_hist_get(const vitals_hist_t *h, vitals_sample_t *out)
{
    size_t first = (h->next + VITALS_HOURS - h->n) % VITALS_HOURS;
    for (size_t i = 0; i < h->n; i++) out[i] = h->s[(first + i) % VITALS_HOURS];
    return h->n;
}
