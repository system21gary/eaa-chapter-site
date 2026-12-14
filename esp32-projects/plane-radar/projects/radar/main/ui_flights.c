/*
 * The Flights tab: the list, the detail pane below it (two pages), and the
 * full page per aircraft.
 */
#include <stdio.h>

#include "esp_log.h"
#include "ui.h"
#include "routes.h"
#include "waveshare_rgb_lcd_port.h"

static const char *TAG = "radar";

/* --- Flight list -----------------------------------------------------------------
 * One row per aircraft: callsign, altitude, climb arrow, distance. All rows
 * share two styles (style_row, style_cell): change a style once and every row
 * follows, like a shared display attribute.                                  */
lv_style_t style_row, style_cell;
lv_obj_t *list_rows, *count_label;
lv_obj_t *tab_flights, *tab_moves, *flights_view, *moves_view;   /* ticket 15 */
lv_obj_t *tab_wx, *wx_view;                                     /* ticket 23 */
lv_obj_t *d_call, *d_reg, *d_alt, *d_speed, *d_route, *d_where, *d_hint;   /* detail pane lines */
lv_obj_t *d_desc, *d_from, *d_to;         /* page 2: full type, from, to */
static bool detail_page2;                        /* tap the pane to switch pages */

/* Ticket 14: what do we know about this flight's route? Honest by design:
 * ROUTE_KNOWN only when hexdb.io has a route AND it fits where the aircraft
 * actually is (route_fits). Demo and privacy-blocked aircraft are never
 * looked up.                                                              */
typedef enum { ROUTE_UNKNOWN, ROUTE_ASKING, ROUTE_KNOWN } route_state_t;

static route_state_t route_state(const aircraft_t *a, route_t *r)
{
    if (fix_us == 0 || a->blocked || !route_callsign_ok(a->callsign)) return ROUTE_UNKNOWN;
    if (!routes_get(a->callsign, r)) return ROUTE_ASKING;
    return route_fits(r, a->lat, a->lon) ? ROUTE_KNOWN : ROUTE_UNKNOWN;
}

static void show_lines(lv_obj_t **lines, size_t n, bool on)
{
    for (size_t i = 0; i < n; i++) {
        if (on) lv_obj_clear_flag(lines[i], LV_OBJ_FLAG_HIDDEN);
        else    lv_obj_add_flag(lines[i], LV_OBJ_FLAG_HIDDEN);
    }
}

/* Fill the detail pane from the selected aircraft. Two pages: the numbers
 * (page 1), or the full type and where it's flying from and to (page 2). */
static void full_page_fill(void);                  /* stage 3: below */

void detail_show(void)
{
    bool none = selected < 0 || (size_t)selected >= traffic_n;
    if (none) full_page_fill();                        /* stage 3: closes it */
    lv_obj_t *page1[] = { d_reg, d_alt, d_speed, d_route, d_where };
    lv_obj_t *page2[] = { d_desc, d_from, d_to };
    show_lines(&d_call, 1, !none);
    show_lines(page1, sizeof(page1) / sizeof(page1[0]), !none && !detail_page2);
    show_lines(page2, sizeof(page2) / sizeof(page2[0]), !none && detail_page2);
    show_lines(&d_hint, 1, none);
    if (none) return;

    const aircraft_t *a = &traffic[selected];
    if (detail_page2) {
        route_t r;
        lv_label_set_text(d_call, a->callsign);
        lv_label_set_text(d_desc, a->desc[0] ? a->desc : a->type);   /* "BOEING 737-800" */
        switch (route_state(a, &r)) {
        case ROUTE_KNOWN:
            lv_label_set_text(d_from, r.from.name[0] ? r.from.name : r.from.icao);
            lv_label_set_text_fmt(d_to, LV_SYMBOL_RIGHT " %s", r.to.name[0] ? r.to.name : r.to.icao);
            break;
        case ROUTE_ASKING:
            lv_label_set_text(d_from, "Route");
            lv_label_set_text(d_to, "looking up");
            break;
        default:                           /* the spec's words, over two lines */
            lv_label_set_text(d_from, "Route");
            lv_label_set_text(d_to, "unknown");
            break;
        }
        return;
    }
    char alt[12];
    traffic_format_altitude(a, alt, sizeof(alt));
    lv_label_set_text(d_call, a->callsign);
    lv_label_set_text_fmt(d_reg, "%s %s", a->reg, a->type);
    if (a->on_ground) lv_label_set_text(d_alt, alt);
    else              lv_label_set_text_fmt(d_alt, "%s %+d", alt, a->vrate_fpm);   /* e.g. 4,500 +1800 */
    lv_label_set_text_fmt(d_speed, "GS %u kt", a->gs_kt);
    route_t r;
    switch (route_state(a, &r)) {          /* "Route unknown" is 164 px: too wide here */
    case ROUTE_KNOWN:                      /* "BHX - AGP": airport codes passengers know */
        lv_label_set_text_fmt(d_route, "%s - %s", r.from.iata[0] ? r.from.iata : r.from.icao,
                              r.to.iata[0] ? r.to.iata : r.to.icao);
        break;
    case ROUTE_ASKING:  lv_label_set_text(d_route, "Route ...");  break;
    default:            lv_label_set_text(d_route, "Route ?");    break;
    }
    /* LVGL's own printf (lv_label_set_text_fmt) has no decimals: "%.1f" printed
     * "f", and anything after it read the wrong argument (it crashed the full
     * page). The C library's snprintf has them: write the text, then set it. */
    char where[32];
    snprintf(where, sizeof(where), "%.1f nm %03u", a->dist_nm, a->bearing_deg);   /* distance, bearing */
    lv_label_set_text(d_where, where);
    full_page_fill();                                        /* stage 3: if it's open, it keeps up */
}

/* Select an aircraft by index (from the radar or the list): highlight its row,
 * scroll the list to it, highlight its blip, show its details. Same again
 * deselects. One function, two ways in: radar and list always agree.        */
void select_aircraft(int idx)
{
    selected = (idx == selected) ? -1 : idx;
    uint32_t n = lv_obj_get_child_cnt(list_rows);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_set_style_bg_opa(lv_obj_get_child(list_rows, i), (int)i == selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
    if (selected >= 0 && (uint32_t)selected < n) {
        lv_obj_scroll_to_view(lv_obj_get_child(list_rows, selected), LV_ANIM_ON);
    }
    blips_highlight();
    if (selected >= 0 && fix_us != 0 && !traffic[selected].blocked) {
        routes_want(traffic[selected].callsign, true);   /* tapped: look it up next */
    }
    ESP_LOGI(TAG, "Selected: %s", selected >= 0 ? traffic[selected].callsign : "none");
    detail_show();
    moves_show();                                            /* stage 4: the Arriving row too */
}

/* The detail pane was tapped: the other page. */
/* --- The full page (ticket 21, stage 3) ---------------------------------------------
 * Tap the detail pane: everything about the selected aircraft, the whole
 * screen, big. It keeps up as new data comes. Tap anywhere to go back.  */
static lv_obj_t *full_page, *fp_call, *fp_airline, *fp_type, *fp_route, *fp_lines[5];

static void full_page_close_cb(lv_event_t *e) { lv_obj_add_flag(full_page, LV_OBJ_FLAG_HIDDEN); }

void full_page_create(void)
{
    full_page = lv_obj_create(lv_scr_act());             /* made last: on top of the screen */
    lv_obj_remove_style_all(full_page);
    lv_obj_set_size(full_page, EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES);
    lv_obj_set_style_bg_color(full_page, C_PANE, 0);
    lv_obj_set_style_bg_opa(full_page, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(full_page, 24, 0);
    lv_obj_set_style_pad_row(full_page, 6, 0);
    lv_obj_set_flex_flow(full_page, LV_FLEX_FLOW_COLUMN);
    lv_obj_clear_flag(full_page, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(full_page, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(full_page, full_page_close_cb, LV_EVENT_CLICKED, NULL);
    fp_call    = text(full_page, "", &lv_font_montserrat_48, lv_color_white());
    fp_airline = text(full_page, "", FONT_BIG, lv_color_white());
    fp_type    = text(full_page, "", FONT_BIG, lv_palette_main(LV_PALETTE_GREY));
    fp_route   = text(full_page, "", FONT_BIG, lv_palette_main(LV_PALETTE_LIGHT_BLUE));
    for (int i = 0; i < 5; i++) fp_lines[i] = text(full_page, "", FONT_BIG, lv_color_white());
    lv_obj_t *hint = text(full_page, "Tap anywhere to go back", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));
    lv_obj_set_style_pad_top(hint, 10, 0);
    lv_obj_set_width(fp_route, LV_PCT(100));
    lv_label_set_long_mode(fp_route, LV_LABEL_LONG_DOT);     /* long airport names: "..." */
}

/* Fill it from the selected aircraft (if it's open); close it if there's none. */
static void full_page_fill(void)
{
    if (full_page == NULL || lv_obj_has_flag(full_page, LV_OBJ_FLAG_HIDDEN)) return;
    if (selected < 0 || (size_t)selected >= traffic_n) { lv_obj_add_flag(full_page, LV_OBJ_FLAG_HIDDEN); return; }
    const aircraft_t *a = &traffic[selected];
    lv_label_set_text(fp_call, a->callsign[0] ? a->callsign : a->hex);
    lv_obj_set_style_text_color(fp_call, altitude_color(a), 0);
    airline_t al;
    if (!a->blocked && routes_airline(a->callsign, &al))
        lv_label_set_text_fmt(fp_airline, "%s   (radio: \"%s\")", al.name, al.radio);
    else
        lv_label_set_text(fp_airline, a->source == AC_SOURCE_OGN ? "Glider network (OGN)" : "");
    lv_label_set_text_fmt(fp_type, "%s   %s%s%s%s", a->blocked ? "Blocked" : a->reg, a->desc[0] ? a->desc : a->type,
                          a->desc[0] && a->type[0] ? " (" : "", a->desc[0] ? a->type : "", a->desc[0] && a->type[0] ? ")" : "");
    route_t r;
    switch (route_state(a, &r)) {
    case ROUTE_KNOWN:
        lv_label_set_text_fmt(fp_route, "%s (%s)  " LV_SYMBOL_RIGHT "  %s (%s)",
                              r.from.name[0] ? r.from.name : r.from.icao, r.from.iata[0] ? r.from.iata : r.from.icao,
                              r.to.name[0] ? r.to.name : r.to.icao, r.to.iata[0] ? r.to.iata : r.to.icao);
        break;
    case ROUTE_ASKING: lv_label_set_text(fp_route, "Route: looking it up");  break;
    default:           lv_label_set_text(fp_route, "Route unknown");          break;
    }
    char alt[12];
    traffic_format_altitude(a, alt, sizeof(alt));
    bool fl = alt[0] == 'F' || alt[0] == 'G';                /* FL350 and GND have no "ft" */
    int climb = traffic_climb_sign(a);
    lv_label_set_text_fmt(fp_lines[0], "Altitude  %s%s%s", alt, fl ? "" : " ft",
                          climb > 0 ? "   climbing" : climb < 0 ? "   descending" : a->on_ground ? "" : "   level");
    if (a->vrate_fpm && !a->on_ground) lv_label_set_text_fmt(fp_lines[1], "Vertical speed  %+d ft/min", a->vrate_fpm);
    else                               lv_label_set_text(fp_lines[1], "Vertical speed  -");
    lv_label_set_text_fmt(fp_lines[2], "Ground speed  %u kt     Track  %03u" "\xC2\xB0", a->gs_kt, a->track_deg);
    char line[96];                                       /* decimals: snprintf, not LVGL's printf */
    snprintf(line, sizeof(line), "%.1f nm from %s, bearing %03u" "\xC2\xB0", a->dist_nm, centre->code, a->bearing_deg);
    lv_label_set_text(fp_lines[3], line);
    snprintf(line, sizeof(line), "Squawk %s     %s, position %.0f s old", a->squawk[0] ? a->squawk : "-",
             a->source == AC_SOURCE_OGN ? "OGN" : "ADS-B", a->pos_age_s);
    lv_label_set_text(fp_lines[4], line);
}

/* The detail pane was tapped (ticket 21, stage 3): the full page. */
void detail_tapped_cb(lv_event_t *e)
{
    if (selected < 0) return;
    lv_obj_clear_flag(full_page, LV_OBJ_FLAG_HIDDEN);
    full_page_fill();
}

/* A row was tapped. */
static void row_clicked_cb(lv_event_t *e)
{
    select_aircraft((int)(intptr_t)lv_event_get_user_data(e));
}

/* (Re)draw every row from the traffic table. */
void list_show(void)
{
    lv_coord_t scroll_y = lv_obj_get_scroll_y(list_rows);   /* keep your place in the list */
    lv_obj_clean(list_rows);                           /* delete the old rows */
    for (size_t i = 0; i < traffic_n; i++) {
        const aircraft_t *a = &traffic[i];
        char alt[12], dist[12];
        traffic_format_altitude(a, alt, sizeof(alt));
        if (a->dist_nm < 100)       snprintf(dist, sizeof(dist), "%.1f", a->dist_nm);
        else if (a->dist_nm < 1000) snprintf(dist, sizeof(dist), "%.0f", a->dist_nm);
        else                        snprintf(dist, sizeof(dist), "999+");   /* e.g. EGBB traffic seen from Albany */
        int climb = traffic_climb_sign(a);

        lv_obj_t *row = list_row(list_rows);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, row_clicked_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);   /* remember which */
        if ((int)i == selected) lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        cell(row, a->callsign, 104, LV_TEXT_ALIGN_LEFT, lv_color_white());
        cell(row, alt, 76, LV_TEXT_ALIGN_RIGHT,
             a->on_ground ? lv_palette_main(LV_PALETTE_GREY) : lv_color_white());
        cell(row, climb > 0 ? LV_SYMBOL_UP : climb < 0 ? LV_SYMBOL_DOWN : "", 24, LV_TEXT_ALIGN_CENTER,
             climb > 0 ? lv_palette_main(LV_PALETTE_GREEN) : lv_palette_main(LV_PALETTE_AMBER));
        cell(row, dist, 56, LV_TEXT_ALIGN_RIGHT, lv_palette_main(LV_PALETTE_GREY));
    }
    lv_obj_update_layout(list_rows);
    lv_obj_scroll_to_y(list_rows, scroll_y, LV_ANIM_OFF);
}
