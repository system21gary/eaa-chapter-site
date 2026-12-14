/*
 * The airport picker: presets, Recent, a typed code, and what changes
 * when the centre moves.
 */
#include <string.h>

#include "esp_log.h"
#include "ui.h"
#include "ogn.h"

static const char *TAG = "radar";

/* --- Airport picker ----------------------------------------------------------------
 * Tap the code in the radar's top-left corner. Pick a preset; the airport's
 * NAME is shown first, so a slip of the finger changes nothing until you tap
 * Switch. Then the radar, list and detail all re-centre on it.             */
static lv_obj_t *picker, *pick_confirm_row, *pick_name, *centre_chip_label;
lv_obj_t *centre_chip;                               /* ticket 23: its edge shows VFR, IFR... */
static lv_obj_t *pick_presets, *pick_type_row, *pick_ta, *pick_msg, *pick_kb;
static const airport_t *pick_pending;              /* chosen, not yet confirmed */
const airport_t *recent[RECENT_MAX];         /* newest first; saved as "rec" (ticket 18) */
static lv_obj_t *pick_recent_row, *pick_recent;

/* Put 'a' at the front of the Recent list, without duplicates. */
static void recent_add(const airport_t *a)
{
    size_t i = 0;
    while (i < RECENT_MAX - 1 && recent[i] != NULL && recent[i] != a) i++;   /* where 'a' was, or the end */
    for (; i > 0; i--) recent[i] = recent[i - 1];                            /* shuffle the others down */
    recent[0] = a;
}

static void pick_chip(lv_obj_t *parent, const airport_t *a);  /* declared: defined below */

static void recent_show(void)
{
    lv_obj_clean(pick_recent);
    size_t n = 0;
    for (size_t i = 0; i < RECENT_MAX && recent[i]; i++, n++) pick_chip(pick_recent, recent[i]);
    if (n) lv_obj_clear_flag(pick_recent_row, LV_OBJ_FLAG_HIDDEN);
    else   lv_obj_add_flag(pick_recent_row, LV_OBJ_FLAG_HIDDEN);
}

/* The airport the Movements board watches (ticket 18). Normally the radar's
 * centre ("linked"); hold the Movements tab to keep watching this one while
 * the radar moves elsewhere. The log is kept, each event tagged.         */

void watched_set(const airport_t *a)
{
    if (a == watched) return;
    watched = a;
    adsb_watch(a);                                          /* the board starts afresh; the log stays */
    settings_save_str("wch", a->code);
    moves_show();
}

/* Recent as text, "KALB,5B2,EGNX", for NVS. */
static void recent_save(void)
{
    char text[sizeof(saved_recent)] = "";
    for (size_t i = 0; i < RECENT_MAX && recent[i]; i++) {
        if (i) strlcat(text, ",", sizeof(text));
        strlcat(text, recent[i]->code, sizeof(text));
    }
    settings_save_str("rec", text);
}

/* Move the whole radar to a new centre. */
void centre_set(const airport_t *a)
{
    if (centre && centre != a) recent_add(centre);         /* where we were goes to Recent */
    centre = a;
    settings_save_str("ctr", a->code);                      /* ticket 18: remembered */
    recent_save();
    traffic_compute_geometry(traffic, traffic_n, a->lat, a->lon);   /* new distances */
    traffic_sort(traffic, traffic_n);
    selected = -1;
    radar_draw_background();
    blips_place();
    blips_highlight();
    list_show();
    detail_show();
    lv_label_set_text(centre_chip_label, a->code);
    if (rwy_obj) lv_obj_invalidate(rwy_obj);                 /* stage 4: this airport's runways */
    ogn_watch(a);                                            /* ticket 18: gliders follow the radar */
    weather_watch(a);                                        /* ticket 23: and the weather */
    adsb_runways_at(a);                                      /* ticket 24: and the runway in use */
    use_radar_update();                                      /* nothing known here yet */
    wx_chip_show();                                          /* its colour, when it comes */
    wx_radar_update();                                       /* stage 3: no arrow until then */
    wx_show();
    if (linked) watched_set(a);                              /* Movements follows too, unless unlinked */
    adsb_refresh_now();                                      /* fetch the new area straight away */
    ESP_LOGI(TAG, "Centre: %s, %s (%.4f, %.4f)", a->code, a->name, a->lat, a->lon);
}

/* Show "Name, CODE" and the Switch button: one tap to confirm. */
static void pick_offer(const airport_t *a)
{
    pick_pending = a;
    lv_label_set_text_fmt(pick_name, "%s, %s", a->name, a->code);
    lv_obj_clear_flag(pick_confirm_row, LV_OBJ_FLAG_HIDDEN);
}

static void pick_chip_cb(lv_event_t *e)    { pick_offer((const airport_t *)lv_event_get_user_data(e)); }
static void pick_open_cb(lv_event_t *e)
{
    pick_pending = NULL;
    lv_obj_add_flag(pick_confirm_row, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(pick_msg, "");
    recent_show();
    lv_obj_clear_flag(picker, LV_OBJ_FLAG_HIDDEN);
}
/* Typing mode: hide the preset buttons, show the code box and the keyboard. */
static void pick_typing(bool on)
{
    if (on) {
        lv_obj_add_flag(pick_presets, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(pick_recent_row, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(pick_kb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(pick_type_row, LV_OBJ_FLAG_HIDDEN);
        lv_textarea_set_text(pick_ta, "");
        lv_label_set_text(pick_msg, "3 or 4 letters: ICAO (EGBB) or IATA (BHX)");
        lv_obj_add_flag(pick_confirm_row, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_clear_flag(pick_presets, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(pick_kb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(pick_type_row, LV_OBJ_FLAG_HIDDEN);
        recent_show();
    }
}

static void pick_type_cb(lv_event_t *e) { pick_typing(true); }

/* The keyboard's tick (READY) or close (CANCEL) key. */
static void pick_kb_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CANCEL) {
        pick_typing(false);
        return;
    }
    if (code != LV_EVENT_READY) return;
    const char *typed = lv_textarea_get_text(pick_ta);
    const airport_t *a = find_place(typed);
    if (a) {
        pick_typing(false);
        pick_offer(a);                                     /* name first, then Switch */
    } else {
        lv_label_set_text_fmt(pick_msg, "No airport \"%s\". Try its ICAO (EGBB) or IATA (BHX) code", typed);
        ESP_LOGW(TAG, "Unknown airport code \"%s\"", typed);
    }
}

static void pick_close_cb(lv_event_t *e)
{
    pick_typing(false);
    lv_obj_add_flag(picker, LV_OBJ_FLAG_HIDDEN);
}
static void pick_switch_cb(lv_event_t *e)
{
    if (pick_pending) centre_set(pick_pending);
    lv_obj_add_flag(picker, LV_OBJ_FLAG_HIDDEN);
}

/* A preset button: the airport travels with it as user_data. */
static void pick_chip(lv_obj_t *parent, const airport_t *a)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_size(b, 110, 52);
    lv_obj_add_event_cb(b, pick_chip_cb, LV_EVENT_CLICKED, (void *)a);
    lv_obj_t *l = text(b, a->code, FONT_BIG, lv_color_white());
    lv_obj_center(l);
}

void build_picker(void)
{
    /* The centre's code in the radar's top-left corner: tap to change it. */
    lv_obj_t *chip = centre_chip = lv_btn_create(lv_scr_act());
    lv_obj_set_size(chip, 96, 44);
    lv_obj_set_pos(chip, 6, 6);
    lv_obj_add_event_cb(chip, pick_open_cb, LV_EVENT_CLICKED, NULL);
    centre_chip_label = text(chip, centre->code, FONT_BIG, lv_color_white());
    lv_obj_center(centre_chip_label);

    picker = lv_obj_create(lv_scr_act());
    lv_obj_set_size(picker, 700, 440);
    lv_obj_center(picker);
    lv_obj_set_style_bg_color(picker, lv_color_hex(0x1b2333), 0);
    lv_obj_set_flex_flow(picker, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(picker, 14, 0);
    text(picker, "Choose the radar's centre", FONT_BIG, lv_color_white());

    pick_presets = flex_row(picker);
    for (size_t i = 0; i < airport_preset_count(); i++) pick_chip(pick_presets, airport_preset(i));
    button(pick_presets, "Type a code", 160, 52, pick_type_cb, NULL);   /* 160: 9 presets still fit 2 rows */

    pick_recent_row = flex_row(picker);                     /* "Recent" + up to 4 buttons */
    text(pick_recent_row, "Recent", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));
    pick_recent = flex_row(pick_recent_row);
    lv_obj_set_width(pick_recent, 560);
    lv_obj_add_flag(pick_recent_row, LV_OBJ_FLAG_HIDDEN);

    pick_type_row = flex_row(picker);                       /* the code box + a hint */
    pick_ta = lv_textarea_create(pick_type_row);
    lv_textarea_set_one_line(pick_ta, true);
    lv_textarea_set_max_length(pick_ta, 4);
    lv_textarea_set_accepted_chars(pick_ta, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789");
    lv_obj_set_width(pick_ta, 160);
    lv_obj_set_style_text_font(pick_ta, FONT_BIG, 0);
    pick_msg = text(pick_type_row, "", FONT_PANE, lv_palette_main(LV_PALETTE_GREY));
    lv_obj_set_width(pick_msg, 470);
    lv_obj_add_flag(pick_type_row, LV_OBJ_FLAG_HIDDEN);       /* shown only while typing */

    pick_confirm_row = flex_row(picker);                        /* hidden until you pick */
    pick_name = text(pick_confirm_row, "", FONT_BIG, lv_palette_main(LV_PALETTE_GREEN));
    lv_obj_set_width(pick_name, LV_PCT(100));
    button(pick_confirm_row, "Switch", 150, 52, pick_switch_cb, NULL);
    lv_obj_add_flag(pick_confirm_row, LV_OBJ_FLAG_HIDDEN);

    button(picker, "Close", 140, 52, pick_close_cb, NULL);
    lv_obj_add_flag(picker, LV_OBJ_FLAG_HIDDEN);

    /* A big keyboard across the bottom of the screen (on top of the picker). */
    pick_kb = lv_keyboard_create(lv_scr_act());
    lv_keyboard_set_mode(pick_kb, LV_KEYBOARD_MODE_TEXT_UPPER);
    lv_keyboard_set_textarea(pick_kb, pick_ta);
    lv_obj_set_size(pick_kb, 800, 240);
    lv_obj_align(pick_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_text_font(pick_kb, FONT_BIG, 0);
    lv_obj_add_event_cb(pick_kb, pick_kb_cb, LV_EVENT_ALL, NULL);
    lv_obj_add_flag(pick_kb, LV_OBJ_FLAG_HIDDEN);
}
