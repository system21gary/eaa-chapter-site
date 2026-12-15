/*
 * Mom's Radar · map.c: which state or province a position is in, from the
 * outlines in map_data.c. Pure C: tested on a desktop (tools/test_host.c).
 */
#include "map_data.h"

#include <stdbool.h>

/* Is (lat, lon), in ten-thousandths of a degree, inside this outline?
 * Ray casting: count the edges crossed going east; odd means inside.  */
static bool inside(const map_line_t *l, int32_t lat, int32_t lon)
{
    bool in = false;
    for (uint16_t i = 0, j = l->n - 1; i < l->n; j = i++) {
        const map_pt_t *a = &MAP_PTS[l->first + i], *b = &MAP_PTS[l->first + j];
        if ((a->lat > lat) != (b->lat > lat)) {
            double x = a->lon + (double)(lat - a->lat) * (b->lon - a->lon) / (b->lat - a->lat);
            if (lon < x) in = !in;
        }
    }
    return in;
}

const map_region_t *map_region_at(double lat_deg, double lon_deg)
{
    int32_t lat = (int32_t)(lat_deg * 100), lon = (int32_t)(lon_deg * 100);   /* hundredths: the boxes */
    int32_t lat4 = (int32_t)(lat_deg * 1e4), lon4 = (int32_t)(lon_deg * 1e4);  /* ten-thousandths: the points */
    for (size_t r = 0; r < MAP_REGION_COUNT; r++) {
        const map_region_t *g = &MAP_REGIONS[r];
        if (lat < g->box[0] || lat > g->box[2] || lon < g->box[1] || lon > g->box[3]) continue;
        for (uint16_t k = 0; k < g->n; k++) {
            const map_line_t *l = &MAP_LINES[g->first + k];
            if (lat < l->box[0] || lat > l->box[2] || lon < l->box[1] || lon > l->box[3]) continue;
            if (inside(l, lat4, lon4)) return g;
        }
    }
    return NULL;
}
