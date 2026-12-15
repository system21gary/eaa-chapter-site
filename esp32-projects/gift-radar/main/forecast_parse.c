/*
 * Mom's Radar · forecast_parse.c: Open-Meteo's answer -> forecast_t, and the
 * plain words. Pure C plus cJSON, so it is tested on a PC
 * (tools/test_host.sh) with a real answer kept in tools/fixtures.
 */
#include "forecast.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "cJSON.h"

static int num(const cJSON *o, const char *key, int dflt)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsNumber(v) ? (int)lround(v->valuedouble) : dflt;
}

static int num_at(const cJSON *o, const char *key, int i, int dflt)
{
    const cJSON *a = cJSON_GetObjectItemCaseSensitive(o, key);
    const cJSON *v = cJSON_IsArray(a) ? cJSON_GetArrayItem(a, i) : NULL;
    return cJSON_IsNumber(v) ? (int)lround(v->valuedouble) : dflt;
}

bool forecast_parse(const char *json, size_t len, forecast_t *out)
{
    memset(out, 0, sizeof(*out));
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root) return false;
    const cJSON *cur = cJSON_GetObjectItemCaseSensitive(root, "current");
    const cJSON *daily = cJSON_GetObjectItemCaseSensitive(root, "daily");
    const cJSON *times = daily ? cJSON_GetObjectItemCaseSensitive(daily, "time") : NULL;
    bool ok = cJSON_IsObject(cur) && cJSON_IsArray(times)
              && cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(cur, "temperature_2m"))
              && cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(cur, "weather_code"));
    if (ok) {
        out->temp = num(cur, "temperature_2m", 0);
        out->feels = num(cur, "apparent_temperature", out->temp);
        out->code = num(cur, "weather_code", 3);
        out->wind_mph = num(cur, "wind_speed_10m", -1);
        out->gust_mph = num(cur, "wind_gusts_10m", -1);
        out->is_day = num(cur, "is_day", 1) != 0;
        int n = cJSON_GetArraySize(times);
        for (int i = 0; i < n && out->n_days < FC_DAYS; i++) {
            const cJSON *t = cJSON_GetArrayItem(times, i);
            fc_day_t *d = &out->day[out->n_days];
            if (!cJSON_IsString(t) || sscanf(t->valuestring, "%d-%d-%d", &d->year, &d->month, &d->mday) != 3) break;
            d->code = num_at(daily, "weather_code", i, -1);
            d->t_max = num_at(daily, "temperature_2m_max", i, -100);
            d->t_min = num_at(daily, "temperature_2m_min", i, -100);
            d->rain_pct = num_at(daily, "precipitation_probability_max", i, -1);
            d->wind_mph = num_at(daily, "wind_speed_10m_max", i, -1);
            if (d->code < 0 || d->t_max == -100 || d->t_min == -100) break;   /* the model ends here */
            out->n_days++;
        }
        out->have = out->n_days > 0;
    }
    cJSON_Delete(root);
    return out->have;
}

/* WMO weather interpretation codes, as Open-Meteo documents them. */
const char *fc_words(int code, bool is_day)
{
    switch (code) {
    case 0:  return is_day ? "Sunny" : "Clear";
    case 1:  return is_day ? "Mostly sunny" : "Mostly clear";
    case 2:  return "Partly cloudy";
    case 3:  return "Cloudy";
    case 45: case 48: return "Fog";
    case 51: case 53: return "Drizzle";
    case 55: return "Heavy drizzle";
    case 56: case 57: return "Freezing drizzle";
    case 61: return "Light rain";
    case 63: return "Rain";
    case 65: return "Heavy rain";
    case 66: case 67: return "Freezing rain";
    case 71: return "Light snow";
    case 73: case 77: return "Snow";
    case 75: return "Heavy snow";
    case 80: return "Showers";
    case 81: return "Heavy showers";
    case 82: return "Downpours";
    case 85: case 86: return "Snow showers";
    case 95: return "Thunderstorms";
    case 96: case 99: return "Thunder and hail";
    default: return "Cloudy";
    }
}

fc_icon_t fc_icon(int code, bool is_day)
{
    if (code == 0 || code == 1) return is_day ? FC_SUN : FC_MOON;
    if (code == 2) return is_day ? FC_SUN_CLOUD : FC_CLOUD;
    if (code == 45 || code == 48) return FC_FOG;
    if (code >= 51 && code <= 55) return FC_DRIZZLE;
    if (code == 56 || code == 57 || code == 66 || code == 67) return FC_SLEET;
    if ((code >= 61 && code <= 65) || (code >= 80 && code <= 82)) return FC_RAIN;
    if ((code >= 71 && code <= 77) || code == 85 || code == 86) return FC_SNOW;
    if (code >= 95) return FC_THUNDER;
    return FC_CLOUD;
}

/* Roughly the Beaufort scale, in everyday words. */
const char *fc_wind_words(int mph, int gust_mph)
{
    if (mph < 0) return "";
    if (gust_mph >= 50 || mph >= 39) return "Gales";
    if (mph >= 25 || gust_mph >= 40) return "Very windy";
    if (mph >= 16) return "Windy";
    if (mph >= 8)  return "Breezy";
    if (mph >= 3)  return "Light winds";
    return "Calm";
}

const char *fc_rain_words(int pct)
{
    if (pct < 0)   return "";
    if (pct < 20)  return "Dry";
    if (pct < 50)  return "Might rain";
    if (pct < 80)  return "Rain likely";
    return "Rain expected";
}
