/*
 * ESP32 Plane Radar · awos.c. Ticket 25.
 */
#include "awos.h"
#include "metar.h"

#include <string.h>

#include "cJSON.h"

typedef struct {
    const char *code;                     /* as in the radar's airport table */
    const char *url;
} awos_site_t;

static const awos_site_t AWOS_SITES[] = {
    { "5B2", "https://online.saiawos.com/5B2/desktop/webgetjson.php" },   /* Saratoga County, NY */
};

const char *awos_url(const char *code)
{
    if (code == NULL) return NULL;
    for (size_t i = 0; i < sizeof(AWOS_SITES) / sizeof(AWOS_SITES[0]); i++)
        if (strcmp(code, AWOS_SITES[i].code) == 0) return AWOS_SITES[i].url;
    return NULL;
}

bool awos_parse(const char *json, size_t len, time_t now, wx_report_t *out)
{
    if (json == NULL || len == 0) return false;
    cJSON *root = cJSON_ParseWithLength(json, len);
    const cJSON *m = cJSON_GetObjectItemCaseSensitive(root, "metar");   /* NULL-safe */
    bool ok = cJSON_IsObject(root) && cJSON_IsString(m) && m->valuestring
              && metar_parse(m->valuestring, now, out) && out->wspd >= 0;
    cJSON_Delete(root);
    return ok;
}
