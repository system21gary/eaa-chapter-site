/*
 * ESP32 Plane Radar · web_util.c. Ticket 19 (GJA-1026).
 */
#include "web_util.h"

#include <string.h>

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool form_get(const char *body, const char *key, char *out, size_t len)
{
    if (len == 0) return false;
    out[0] = '\0';
    size_t klen = strlen(key);
    for (const char *p = body; p && *p; ) {
        const char *end = strchr(p, '&');
        if (end == NULL) end = p + strlen(p);
        if ((size_t)(end - p) > klen && strncmp(p, key, klen) == 0 && p[klen] == '=') {
            size_t n = 0;
            for (const char *v = p + klen + 1; v < end && n + 1 < len; v++) {
                char c = *v;
                if (c == '+') c = ' ';                         /* forms send spaces as + */
                else if (c == '%' && end - v > 2 && hexval(v[1]) >= 0 && hexval(v[2]) >= 0) {
                    c = (char)(hexval(v[1]) * 16 + hexval(v[2]));   /* %20 -> space */
                    v += 2;
                }
                if (c == '\0') break;                          /* never let %00 cut a string short */
                out[n++] = c;
            }
            out[n] = '\0';
            return true;
        }
        if ((size_t)(end - p) == klen && strncmp(p, key, klen) == 0) return true;   /* "key" with no '=' */
        p = *end ? end + 1 : NULL;
    }
    return false;
}

void html_escape(const char *in, char *out, size_t len)
{
    size_t n = 0;
    if (len == 0) return;
    for (; *in; in++) {
        const char *rep = NULL;
        switch (*in) {
        case '<': rep = "&lt;"; break;
        case '>': rep = "&gt;"; break;
        case '&': rep = "&amp;"; break;
        case '"': rep = "&quot;"; break;
        case '\'': rep = "&#39;"; break;
        }
        size_t need = rep ? strlen(rep) : 1;
        if (n + need + 1 > len) break;                         /* cut to fit, never half an entity */
        if (rep) { memcpy(out + n, rep, need); n += need; }
        else out[n++] = *in;
    }
    out[n] = '\0';
}

/* DNS, the part we need: a 12-byte header, the question (a name made of
 * length-prefixed labels, then type and class), and our one answer.      */
size_t dns_reply(const uint8_t *q, size_t qlen, const uint8_t ip[4], uint8_t *out, size_t max)
{
    if (qlen < 12 || qlen > 512) return 0;
    if (q[2] & 0x80) return 0;                                 /* that's a response, not a question */
    if (q[4] != 0 || q[5] != 1) return 0;                      /* exactly one question */
    size_t i = 12;
    while (i < qlen && q[i] != 0) {                            /* walk the name's labels */
        if (q[i] & 0xC0) return 0;                             /* no compression in a question */
        i += 1 + q[i];
    }
    if (i >= qlen || i + 5 > qlen) return 0;                   /* the 0, then type and class */
    size_t qend = i + 5;
    uint16_t qtype = (uint16_t)(q[i + 1] << 8 | q[i + 2]);
    size_t alen = (qtype == 1) ? 16 : 0;                       /* A (IPv4): answer; anything else: no answer */
    if (qend + alen > max) return 0;
    memcpy(out, q, qend);                                      /* header + question, as asked */
    out[2] = 0x84 | (q[2] & 0x01);                             /* response, authoritative, same RD bit */
    out[3] = 0x00;                                             /* no error */
    out[6] = 0; out[7] = alen ? 1 : 0;                         /* answers */
    out[8] = out[9] = out[10] = out[11] = 0;                   /* no authority, no additional */
    if (alen) {
        uint8_t *a = out + qend;
        a[0] = 0xC0; a[1] = 0x0C;                              /* the name: "see the question" */
        a[2] = 0; a[3] = 1;                                    /* type A */
        a[4] = 0; a[5] = 1;                                    /* class IN */
        a[6] = 0; a[7] = 0; a[8] = 0; a[9] = 60;               /* time to live: 60 s */
        a[10] = 0; a[11] = 4;                                  /* 4 bytes follow */
        memcpy(a + 12, ip, 4);
    }
    return qend + alen;
}
