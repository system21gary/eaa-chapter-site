/*
 * The Movements tab: arriving, departing and the log, from movements.c.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "ui.h"

/* --- Movements tab (ticket 15) ----------------------------------------------------
 * The adsb task runs the state machine (movements.c) and sends the board
 * with every batch; this only shows it. Arriving on top (soonest first),
 * then the last 8 events, newest first, two lines each.                   */
mv_arriving_t mv_arr[MV_ARRIVING_MAX];
mv_event_t mv_ev[MV_LOG_MAX];
mv_departing_t mv_dep[MV_DEPARTING_MAX];              /* stage 4 */
size_t mv_dep_n;
size_t mv_arr_n, mv_ev_n;
bool mv_live, mv_clock;            /* live data yet? network clock set? */

static lv_obj_t *moves_text(lv_obj_t *parent, const char *t, lv_color_t color)
{
    lv_obj_t *l = text(parent, t, FONT_PANE, color);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);     /* too long: ends in "..." */
    return l;
}

/* Stage 4: where is this aircraft in traffic[] (the 30 shown)? -1 = not there. */
static int traffic_index_of(const char *hex)
{
    for (size_t i = 0; i < traffic_n; i++) {
        if (strcmp(traffic[i].hex, hex) == 0) return (int)i;
    }
    return -1;
}

/* An Arriving or Departing row was tapped: select that aircraft, just like
 * a row in Flights. The row carries the aircraft's hex address (a pointer
 * into mv_arr / mv_dep, which stay put until the next batch redraws them). */
static void moves_row_clicked_cb(lv_event_t *e)
{
    int idx = traffic_index_of((const char *)lv_event_get_user_data(e));
    if (idx >= 0) select_aircraft(idx);                     /* highlight on the radar + details */
}

/* Make a Movements row tappable if its aircraft is on the radar; blue if selected. */
static bool moves_row_tappable(lv_obj_t *row, const char *hex)
{
    int idx = traffic_index_of(hex);
    if (idx < 0) return false;
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row, moves_row_clicked_cb, LV_EVENT_CLICKED, (void *)hex);
    if (idx == selected) lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    return true;
}

void moves_show(void)
{
    if (moves_view == NULL || lv_obj_has_flag(moves_view, LV_OBJ_FLAG_HIDDEN)) return;
    lv_obj_clean(moves_view);
    lv_color_t grey = lv_palette_main(LV_PALETTE_GREY), blue = lv_palette_main(LV_PALETTE_LIGHT_BLUE);
    if (!mv_live)  { moves_text(moves_view, "Live data only", grey);               return; }
    if (!mv_clock) { moves_text(moves_view, "Waiting for the network clock", grey); return; }

    char head[48];                                          /* ticket 18: which airport */
    if (watched && watched != centre) snprintf(head, sizeof(head), "At %s (radar: %s)%s", watched->code, centre->code, linked ? "" : ", held");
    else snprintf(head, sizeof(head), "At %s", watched ? watched->code : "?");
    moves_text(moves_view, head, blue);
    moves_text(moves_view, "Arriving", grey);
    if (mv_arr_n == 0) moves_text(moves_view, "  none right now", grey);
    for (size_t i = 0; i < mv_arr_n; i++) {
        const mv_arriving_t *r = &mv_arr[i];
        lv_obj_t *row = list_row(moves_view);
        char what[16], eta[24];
        if (r->likely)        snprintf(what, sizeof(what), "Likely");
        else                  snprintf(what, sizeof(what), "from %s", r->from);
        if (r->eta_min < 0)   snprintf(eta, sizeof(eta), "-");
        else if (r->eta_min < 1) snprintf(eta, sizeof(eta), "now");
        else                  snprintf(eta, sizeof(eta), "%d min", r->eta_min);   /* an estimate */
        bool on_radar = moves_row_tappable(row, r->hex);      /* stage 4: tap it, if it's on the radar */
        cell(row, r->callsign, 104, LV_TEXT_ALIGN_LEFT,
             on_radar ? lv_color_white() : lv_palette_main(LV_PALETTE_GREY));   /* grey: not among the 30 shown */
        cell(row, what, 112, LV_TEXT_ALIGN_LEFT, r->likely ? lv_palette_main(LV_PALETTE_AMBER) : blue);
        cell(row, eta, 64, LV_TEXT_ALIGN_RIGHT, grey);
    }

    moves_text(moves_view, "Departing", grey);              /* stage 4: up to 3, until 25 nm out */
    if (mv_dep_n == 0) moves_text(moves_view, "  none right now", grey);
    for (size_t i = 0; i < mv_dep_n; i++) {
        const mv_departing_t *r = &mv_dep[i];
        lv_obj_t *row = list_row(moves_view);
        char where[16], dist[16];
        snprintf(where, sizeof(where), r->to[0] ? "to %s" : "", r->to);
        snprintf(dist, sizeof(dist), "%.0f nm", r->dist_nm);
        bool on_radar = moves_row_tappable(row, r->hex);
        cell(row, r->callsign, 104, LV_TEXT_ALIGN_LEFT, on_radar ? lv_color_white() : lv_palette_main(LV_PALETTE_GREY));
        cell(row, where, 112, LV_TEXT_ALIGN_LEFT, lv_palette_main(LV_PALETTE_CYAN));
        cell(row, dist, 64, LV_TEXT_ALIGN_RIGHT, lv_palette_main(LV_PALETTE_GREY));
    }

    moves_text(moves_view, "Movements", grey);
    if (mv_ev_n == 0) moves_text(moves_view, "  none yet", grey);
    for (size_t i = 0; i < mv_ev_n; i++) {
        const mv_event_t *e = &mv_ev[i];
        struct tm z, l;
        gmtime_r(&e->when, &z);
        localtime_r(&e->when, &l);
        char line[96];
        snprintf(line, sizeof(line), "%02d:%02dZ %02d:%02d %s%s %s", z.tm_hour, z.tm_min, l.tm_hour, l.tm_min,
                 e->arrival ? "ARR" : "DEP", e->inferred ? "~" : "", e->callsign);
        moves_text(moves_view, line, e->arrival ? lv_palette_main(LV_PALETTE_GREEN) : lv_palette_main(LV_PALETTE_CYAN));
        bool elsewhere = watched && strcmp(e->field, watched->code) != 0;   /* logged at another airport */
        snprintf(line, sizeof(line), "  %s %s%s%s%s%s", e->tail, e->type,
                 e->other_end[0] ? (e->arrival ? " from " : " to ") : "", e->other_end,
                 elsewhere ? " at " : "", elsewhere ? e->field : "");
        moves_text(moves_view, line, grey);
    }
}
