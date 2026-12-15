/*
 * Mom's Radar · webconfig.c: from Plane Radar 1.0 (tickets 19, 20, 21).
 */
#include "webconfig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>

#include "airports.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "internal_stack.h"
#include "portal.h"
#include "web_util.h"

static const char *TAG = "web";
static webconfig_t W;

/* LAN only: is the visitor on the same network as the radar? */
static bool from_lan(httpd_req_t *req)
{
    struct sockaddr_storage peer;
    socklen_t len = sizeof(peer);
    if (getpeername(httpd_req_to_sockfd(req), (struct sockaddr *)&peer, &len) != 0) return false;
    uint32_t ip;                                               /* network byte order */
    if (peer.ss_family == AF_INET) {
        ip = ((struct sockaddr_in *)&peer)->sin_addr.s_addr;
    } else if (peer.ss_family == AF_INET6) {                   /* IPv4 seen through an IPv6 socket */
        const uint8_t *a = ((struct sockaddr_in6 *)&peer)->sin6_addr.s6_addr;
        static const uint8_t mapped[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };
        if (memcmp(a, mapped, 12) != 0) return false;
        memcpy(&ip, a + 12, 4);
    } else {
        return false;
    }
    esp_netif_ip_info_t me;
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!sta || esp_netif_get_ip_info(sta, &me) != ESP_OK) return false;
    return (ip & me.netmask.addr) == (me.ip.addr & me.netmask.addr);
}

static esp_err_t refuse(httpd_req_t *req)
{
    ESP_LOGW(TAG, "Refused a request from outside the home network");
    return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "The settings are for the home network only");
}

/* Ticket 21: the same rule, for the mirror's pages. */
bool webconfig_allow(httpd_req_t *req)
{
    if (from_lan(req)) return true;
    refuse(req);
    return false;
}

static httpd_handle_t server;
httpd_handle_t webconfig_server(void) { return server; }

#define OUT(...) do { char _b[400]; snprintf(_b, sizeof(_b), __VA_ARGS__); httpd_resp_send_chunk(req, _b, HTTPD_RESP_USE_STRLEN); } while (0)

static void select_u8(httpd_req_t *req, const char *name, const char *label, unsigned now, unsigned from, unsigned to, const char *unit)
{
    OUT("<label>%s</label><select name=%s>", label, name);
    for (unsigned v = from; v <= to; v++) OUT("<option value=%u%s>%u%s</option>", v, v == now ? " selected" : "", v, unit);
    OUT("</select>");
}

static void checkbox(httpd_req_t *req, const char *name, const char *label, bool on)
{
    OUT("<label class=c><input type=checkbox name=%s%s> %s</label>", name, on ? " checked" : "", label);
}

/* The version of an update that failed and was rolled back ("" if none).
 * Through on_internal_stack(): it maps the OTA data (see internal_stack.h). */
static void bad_version(void *arg)
{
    char *out = arg;
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    esp_app_desc_t d;
    if (bad && esp_ota_get_partition_description(bad, &d) == ESP_OK) strlcpy(out, d.version, 33);
}

static esp_err_t page_get(httpd_req_t *req)
{
    if (!from_lan(req)) return refuse(req);
    moms_config_t c;
    W.get(&c);
    char msg[96] = "";
    size_t ql = httpd_req_get_url_query_len(req);
    if (ql > 0 && ql < 40) {                                   /* ?ok after a save */
        char q[48];
        httpd_req_get_url_query_str(req, q, sizeof(q));
        if (strncmp(q, "ok", 2) == 0) strlcpy(msg, "&#10003; Saved", sizeof(msg));
        else if (strncmp(q, "demo", 4) == 0) strlcpy(msg, "&#10003; A pretend flight for 3 minutes: look at the screen", sizeof(msg));
        else if (strncmp(q, "test", 4) == 0) strlcpy(msg, "&#10003; Following it as Gary: it shows on the screen once it's heard flying", sizeof(msg));
        else if (strncmp(q, "stop", 4) == 0) strlcpy(msg, "&#10003; Test stopped: N40CQ is back", sizeof(msg));
        else if (strncmp(q, "bad", 3) == 0) strlcpy(msg, "That isn't a hex code: six characters, 0-9 and a-f, e.g. a1a87e", sizeof(msg));
    }
    char esc[100];
    httpd_resp_set_type(req, "text/html");
    OUT("<!doctype html><html><head><meta name=viewport content='width=device-width,initial-scale=1'><title>Mom's Radar</title><style>");
    OUT("body{font-family:system-ui,sans-serif;background:#0b1220;color:#eee;margin:0;padding:1rem;max-width:34rem}h1{font-size:1.4rem}h2{font-size:1.1rem;margin-top:1.6rem;color:#40e08a}");
    OUT("label{display:block;margin:.8rem 0 .25rem;font-weight:700}label.c{font-weight:400}select,input{font-size:1.05rem;padding:.5rem;border-radius:.5rem;border:1px solid #456;background:#152238;color:#fff;box-sizing:border-box}");
    OUT("select,input:not([type=checkbox]){width:100%%}button{margin-top:1.4rem;width:100%%;font-size:1.15rem;padding:.8rem;border:0;border-radius:.6rem;background:#40e08a;color:#04140b;font-weight:800}");
    OUT(".m{background:#14361f;padding:.6rem;border-radius:.5rem}.n{opacity:.7;font-size:.9rem}</style></head><body><h1>&#9992; Mom's Radar</h1>");
    if (msg[0]) OUT("<p class=m>%s</p>", msg);
    OUT("<p><a href=/health style='color:#9ad'>How the board is doing</a> <span class=n>(memory, Wi-Fi, data sources, last 48 hours)</span></p>");
    OUT("<form method=post action=/save><h2>Screen</h2>");
    select_u8(req, "bright", "Brightness", c.brightness, 20, 100, " %%");
    select_u8(req, "nfrom", "Night clock from (hour)", c.night_from, 0, 23, ":00");
    select_u8(req, "nto", "...until (hour)", c.night_to, 0, 23, ":00");
    OUT("<p class=n>From = until: no night clock.</p>");
    select_u8(req, "npct", "Brightness at night", c.night_pct, 20, 100, " %%");
    checkbox(req, "h12", "12-hour clock (7:15 pm)", c.h12);
    OUT("<h2>Planes</h2><label>How far the radar reaches from Birmingham Airport</label><select name=range>");
    for (size_t i = 0; i < W.nranges; i++)
        OUT("<option value=%u%s>%u nm (%u miles)</option>", W.ranges[i], W.ranges[i] == c.range_nm ? " selected" : "",
            W.ranges[i], (unsigned)(W.ranges[i] * 1.15078f + 0.5f));
    OUT("</select>");
    checkbox(req, "sweep", "Sweep turning", c.sweep);
    OUT("<button>Save</button></form>");
    OUT("<h2>Where's Gary?</h2><p class=n>Try the window and the \"Gary is flying\" question with a pretend flight round Saratoga for 3 minutes. Nothing is saved.</p>");
    OUT("<form method=post action=/demo><button style='background:#e6a04d'>Pretend Gary is flying</button></form>");
    char th[7] = "";
    uint32_t left = 0;
    if (W.test_status) W.test_status(th, &left);
    OUT("<h3>Test with a real aircraft</h3>");
    if (th[0]) {
        OUT("<p>Following <b>%s</b> as Gary, in N40CQ's place: %u minute%s left. Nothing is saved.</p>", th, (unsigned)left, left == 1 ? "" : "s");
        char heard[200] = "";
        if (W.test_heard) W.test_heard(heard, sizeof(heard));
        char heard_esc[300];
        html_escape(heard, heard_esc, sizeof(heard_esc));
        if (heard[0]) OUT("<p>%s <a style='color:#9ad' href=/>Refresh</a></p>", heard_esc);
        OUT("<form method=post action=/test><input type=hidden name=hex value=''><button style='background:#e6a04d'>Stop the test</button></form>");
    } else {
        OUT("<p class=n>Follow any aircraft as if it were Gary, for an hour, in N40CQ's place: the map, the words and \"Gary is flying!\" all work as for real. "
            "Its hex code (ICAO address) is on <a style='color:#9ad' href='https://globe.adsb.fi/'>globe.adsb.fi</a>. Nothing is saved.</p>");
        OUT("<form method=post action=/test><label>Hex code</label><input name=hex maxlength=6 placeholder=a1a87e autocapitalize=none autocomplete=off>");
        OUT("<button style='background:#e6a04d'>Follow it as Gary</button></form>");
    }
    html_escape(c.wifi, esc, sizeof(esc));
    OUT("<h2>Wi-Fi</h2><p class=n>Now on <b>%s</b>. To change it, give the new one; the radar restarts and joins it.</p>", esc);
    OUT("<form method=post action=/wifi><label>New Wi-Fi name</label><input name=ssid maxlength=32 autocapitalize=none>");
    OUT("<label>Its password</label><input name=pass type=password maxlength=63 autocapitalize=none><button>Change Wi-Fi and restart</button></form>");
    /* Ticket 20: updates over Wi-Fi */
    const esp_app_desc_t *me = esp_app_get_description();
    char ver[40];
    html_escape(me->version, ver, sizeof(ver));
    OUT("<h2>Update</h2><p class=n>Running <b>%s</b>, built %s %s.</p>", ver, me->date, me->time);
    char bad_ver[33] = "";                                       /* an update that rolled back */
    on_internal_stack(bad_version, bad_ver);                     /* reads otadata: not on our PSRAM stack */
    if (bad_ver[0]) {
        html_escape(bad_ver, ver, sizeof(ver));
        OUT("<p class=m style='background:#4a2a08'>The update to <b>%s</b> didn't start properly, so the radar went back to this version.</p>", ver);
    }
    if (!esp_ota_get_next_update_partition(NULL)) {
        OUT("<p class=n>No update slot: flash by USB once.</p>");
    } else {
        OUT("<label>Firmware file (build\\moms_radar.bin)</label><input type=file id=fw accept=.bin>");
        OUT("<button type=button onclick=up()>Install update</button><p id=us class=n></p>");
        OUT("<script>function up(){var f=document.getElementById('fw').files[0],s=document.getElementById('us');"
            "if(!f){s.textContent='Choose the .bin file first.';return}var x=new XMLHttpRequest();x.open('POST','/update');"
            "x.upload.onprogress=function(e){s.textContent='Sending: '+Math.round(e.loaded*100/e.total)+'%%'};");
        OUT("x.onload=function(){s.textContent=x.responseText};x.onerror=function(){s.textContent='Lost the connection: try again.'};"
            "s.textContent='Sending...';x.send(f)}</script>");
    }
    OUT("<p class=n>Home network only. Data: adsb.fi, OGN, Open-Meteo (Met Office), OurAirports, Natural Earth.</p></body></html>");
    return httpd_resp_send_chunk(req, NULL, 0);
}

static int read_body(httpd_req_t *req, char *body, size_t size)
{
    if (req->content_len >= size) return -1;
    int got = 0;
    while (got < (int)req->content_len) {
        int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r <= 0) return -1;
        got += r;
    }
    body[got] = '\0';
    return got;
}

static unsigned num(const char *body, const char *key, unsigned lo, unsigned hi, unsigned dflt)
{
    char v[8];                                                 /* never trust a number from a form: */
    if (!form_get(body, key, v, sizeof(v)) || !v[0] || strlen(v) > 3) return dflt;
    for (const char *p = v; *p; p++) if (*p < '0' || *p > '9') return dflt;   /* digits only */
    unsigned x = (unsigned)strtoul(v, NULL, 10);
    return x < lo ? lo : x > hi ? hi : x;                     /* and in range */
}

static esp_err_t back(httpd_req_t *req, const char *query)
{
    char loc[24];
    snprintf(loc, sizeof(loc), "/?%s", query);
    httpd_resp_set_status(req, "303 See Other");                /* back to the page, which shows the result */
    httpd_resp_set_hdr(req, "Location", loc);
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t save_post(httpd_req_t *req)
{
    if (!from_lan(req)) return refuse(req);
    char body[400], v[8];
    if (read_body(req, body, sizeof(body)) < 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Too long");
    moms_config_t c;
    W.get(&c);                                                 /* start from what's there */
    unsigned r = num(body, "range", 0, 255, c.range_nm);
    for (size_t i = 0; i < W.nranges; i++) if (W.ranges[i] == r) c.range_nm = (uint8_t)r;   /* only real ranges */
    c.brightness = (uint8_t)num(body, "bright", 20, 100, c.brightness);
    c.sweep = form_get(body, "sweep", v, sizeof(v));           /* checkboxes: present = on */
    c.night_from = (uint8_t)num(body, "nfrom", 0, 23, c.night_from);
    c.night_to = (uint8_t)num(body, "nto", 0, 23, c.night_to);
    c.night_pct = (uint8_t)num(body, "npct", 20, 100, c.night_pct);
    c.h12 = form_get(body, "h12", v, sizeof(v));
    W.set(&c);
    ESP_LOGI(TAG, "Settings saved from the page");
    return back(req, "ok");
}

static esp_err_t demo_post(httpd_req_t *req)
{
    if (!from_lan(req)) return refuse(req);
    if (W.demo) W.demo();
    return back(req, "demo");
}

static esp_err_t test_post(httpd_req_t *req)
{
    if (!from_lan(req)) return refuse(req);
    char body[64], hex[16] = "";
    if (read_body(req, body, sizeof(body)) < 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Too long");
    form_get(body, "hex", hex, sizeof(hex));
    if (!W.test || !W.test(hex)) return back(req, "bad");
    return back(req, hex[0] ? "test" : "stop");
}

/* Plane Radar 1.0's mirror (/mirror, polling /data.json every second) isn't
 * in Mom's Radar. A browser tab left open on it from before the board was
 * flashed would fill the log with 404 warnings: answer it quietly instead,
 * say so once in the log, and send a reloaded /mirror to the settings page. */
static esp_err_t old_mirror_get(httpd_req_t *req)
{
    static bool said;
    if (!said) {
        said = true;
        ESP_LOGW(TAG, "An old Plane Radar mirror page is still open somewhere (asking for %s): close or reload it", req->uri);
    }
    if (strcmp(req->uri, "/mirror") == 0) {
        httpd_resp_set_status(req, "302 Found");
        httpd_resp_set_hdr(req, "Location", "/");
        return httpd_resp_send(req, NULL, 0);
    }
    httpd_resp_set_status(req, "410 Gone");
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, "This is Mom's Radar: there is no mirror. Close this page.");
}

static void restart_cb(void *arg) { esp_restart(); }

static esp_err_t wifi_post(httpd_req_t *req)
{
    if (!from_lan(req)) return refuse(req);
    char body[300], ssid[33] = "", pass[64] = "";
    if (read_body(req, body, sizeof(body)) < 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Too long");
    form_get(body, "ssid", ssid, sizeof(ssid));
    form_get(body, "pass", pass, sizeof(pass));
    if (!ssid[0] || (pass[0] && strlen(pass) < 8))
        return httpd_resp_sendstr(req, "<p>Not changed: give a network name, and a password of at least 8 characters (or none). <a href=/>Back</a>");
    wifi_creds_save(ssid, pass);
    httpd_resp_sendstr(req, "<!doctype html><meta name=viewport content='width=device-width'><body style='font-family:sans-serif'>"
                            "<h2>Saved</h2><p>The radar restarts and joins the new Wi-Fi. If it can't, after 10 minutes the screen offers Wi-Fi setup from a phone.</p>");
    static esp_timer_handle_t t;
    const esp_timer_create_args_t args = { .callback = restart_cb, .name = "restart" };
    if (esp_timer_create(&args, &t) == ESP_OK) esp_timer_start_once(t, 3000000);
    return ESP_OK;
}

/* --- Ticket 20: an update, sent from the page -----------------------------------
 * The browser sends the .bin file as the request body. We write it into the
 * slot we're NOT running from, piece by piece (4 KB at a time: the whole file
 * never needs to fit in memory). esp_ota_end() checks it's a complete,
 * uncorrupted ESP32 image; we also check it's a Mom's Radar build. Only
 * then is it made the one to boot next. If it then fails to start, the
 * bootloader goes back to this one by itself (see main.c: the trial).  */
static esp_err_t update_fail(httpd_req_t *req, esp_ota_handle_t ota, const char *why)
{
    if (ota) esp_ota_abort(ota);
    ESP_LOGW(TAG, "Update refused: %s", why);
    httpd_resp_set_status(req, "400 Bad Request");
    return httpd_resp_sendstr(req, why);
}

/* The steps of an update that read or change the OTA data, or map the new
 * image to check it: on an internal-RAM stack (see internal_stack.h). */
typedef struct { const esp_partition_t *next; size_t len; esp_ota_handle_t ota; esp_err_t err; } ota_step_t;
static void ota_begin_step(void *p) { ota_step_t *s = p; s->err = esp_ota_begin(s->next, s->len, &s->ota); }
static void ota_end_step(void *p) { ota_step_t *s = p; s->err = esp_ota_end(s->ota); }
static void ota_boot_step(void *p) { ota_step_t *s = p; s->err = esp_ota_set_boot_partition(s->next); }

static esp_err_t update_post(httpd_req_t *req)
{
    if (!from_lan(req)) return refuse(req);
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    if (!next) return update_fail(req, 0, "No update slot: flash by USB once.");
    if (req->content_len < 64 * 1024 || req->content_len > next->size)
        return update_fail(req, 0, "Not installed: that file is the wrong size for this firmware (build\\moms_radar.bin).");
    char *buf = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
    if (!buf) return update_fail(req, 0, "Not installed: out of memory.");
    ESP_LOGI(TAG, "Update: %u bytes into %s", (unsigned)req->content_len, next->label);
    ota_step_t st = { .next = next, .len = req->content_len, .err = ESP_ERR_NO_MEM };
    on_internal_stack(ota_begin_step, &st);                     /* erases just enough of the slot */
    esp_ota_handle_t ota = st.err == ESP_OK ? st.ota : 0;
    esp_err_t err = st.err;
    size_t got = 0;
    int timeouts = 0;
    while (err == ESP_OK && got < req->content_len) {
        size_t want = req->content_len - got < 4096 ? req->content_len - got : 4096;
        int r = httpd_req_recv(req, buf, want);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 6) continue;   /* slow Wi-Fi: up to 30 s of silence */
        if (r <= 0) { err = ESP_FAIL; break; }
        timeouts = 0;                                            /* data came: count from zero again */
        if (got == 0 && (uint8_t)buf[0] != 0xE9) {               /* every ESP32 image starts with 0xE9 */
            free(buf);
            return update_fail(req, ota, "Not installed: that isn't an ESP32 firmware file.");
        }
        err = esp_ota_write(ota, buf, r);
        got += r;
    }
    free(buf);
    if (err != ESP_OK) return update_fail(req, ota, "Not installed: the upload was cut short. Try again.");
    st.ota = ota;
    st.err = ESP_ERR_NO_MEM;
    on_internal_stack(ota_end_step, &st);                       /* checks the whole image */
    err = st.err;
    if (err != ESP_OK) return update_fail(req, 0, "Not installed: the file is damaged or incomplete.");
    esp_app_desc_t d;
    if (esp_ota_get_partition_description(next, &d) != ESP_OK ||
        strcmp(d.project_name, esp_app_get_description()->project_name) != 0)
        return update_fail(req, 0, "Not installed: that's firmware for something else, not Mom's Radar.");
    st.err = ESP_ERR_NO_MEM;
    on_internal_stack(ota_boot_step, &st);
    if (st.err != ESP_OK) return update_fail(req, 0, "Not installed: couldn't select it.");
    ESP_LOGI(TAG, "Update to %s installed: restarting", d.version);
    char msg[160];
    snprintf(msg, sizeof(msg), "Installed %.32s. The radar restarts now; it keeps the new version once it has run for a minute.", d.version);
    httpd_resp_sendstr(req, msg);
    static esp_timer_handle_t t;                               /* let the answer reach the browser */
    const esp_timer_create_args_t args = { .callback = restart_cb, .name = "restart" };
    if (esp_timer_create(&args, &t) == ESP_OK) esp_timer_start_once(t, 2000000);
    return ESP_OK;
}

void webconfig_start(const webconfig_t *cfg)
{
    if (server) return;                                        /* already running (Wi-Fi came back) */
    W = *cfg;
    httpd_config_t hc = HTTPD_DEFAULT_CONFIG();
    hc.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;        /* its stack in PSRAM */
    hc.stack_size = 6144;
    hc.max_open_sockets = 5;                                   /* ticket 21: a TV and a laptop watching too */
    hc.lru_purge_enable = true;
    hc.max_uri_handlers = 12;                                  /* 10 in use (8 here, 2 in healthweb.c) */
    if (httpd_start(&server, &hc) != ESP_OK) { ESP_LOGE(TAG, "Settings page didn't start"); return; }
    const httpd_uri_t u[] = {
        { .uri = "/", .method = HTTP_GET, .handler = page_get },
        { .uri = "/save", .method = HTTP_POST, .handler = save_post },
        { .uri = "/wifi", .method = HTTP_POST, .handler = wifi_post },
        { .uri = "/update", .method = HTTP_POST, .handler = update_post },   /* ticket 20 */
        { .uri = "/demo", .method = HTTP_POST, .handler = demo_post },       /* gift: a pretend flight */
        { .uri = "/test", .method = HTTP_POST, .handler = test_post },       /* gift: a real aircraft as Gary */
        { .uri = "/data.json", .method = HTTP_GET, .handler = old_mirror_get },   /* 1.0's mirror, gone */
        { .uri = "/mirror", .method = HTTP_GET, .handler = old_mirror_get },
    };
    for (size_t i = 0; i < sizeof(u) / sizeof(u[0]); i++) httpd_register_uri_handler(server, &u[i]);
    esp_netif_ip_info_t me;
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (sta && esp_netif_get_ip_info(sta, &me) == ESP_OK) ESP_LOGI(TAG, "Settings page: http://" IPSTR "/", IP2STR(&me.ip));
}
