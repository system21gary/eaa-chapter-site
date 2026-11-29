/*
 * ESP32 Plane Radar · portal.c. Ticket 19 (GJA-1026).
 * Captive-portal idea from ESP-IDF's example (public domain); the DNS reply
 * and form reading are our own, in web_util.c, tested on a desktop.
 */
#include "portal.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "nvs.h"
#include "web_util.h"

static const char *TAG = "setup";

#define NVS_NS   "radar"
#define AP_SSID  "PlaneRadar-Setup"
#define MAX_NETS 20

static char ap_pass[9];                     /* 8 digits, new each time */
static char (*nets)[33];                    /* networks found by the scan, strongest first */
static int8_t *nets_rssi;                   /* (in PSRAM, and only in setup mode) */
static int nets_n;

/* --- the saved Wi-Fi ------------------------------------------------------------- */
bool wifi_creds_load(char *ssid, size_t ssid_len, char *pass, size_t pass_len)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    bool ok = nvs_get_str(h, "wssid", ssid, &ssid_len) == ESP_OK && ssid[0];
    if (ok && nvs_get_str(h, "wpass", pass, &pass_len) != ESP_OK) pass[0] = '\0';
    nvs_close(h);
    return ok;
}

void wifi_creds_save(const char *ssid, const char *pass)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, "wssid", ssid);
    nvs_set_str(h, "wpass", pass);
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "Saved Wi-Fi \"%s\"", ssid);           /* the name only: never log a password */
}

/* An empty name, not no name: "set up again", unlike a board that never had
 * Wi-Fi saved (which may copy the one built into the code, see main.c).  */
void wifi_creds_forget(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, "wssid", "");
    nvs_erase_key(h, "wpass");
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "Wi-Fi forgotten");
}

bool wifi_creds_ever_saved(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t len = 0;
    bool there = nvs_get_str(h, "wssid", NULL, &len) == ESP_OK;   /* even if empty */
    nvs_close(h);
    return there;
}

const char *portal_ssid(void) { return AP_SSID; }
const char *portal_password(void) { return ap_pass; }

/* --- DNS: every name is us -------------------------------------------------------- */
static void dns_task(void *arg)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (s < 0 || bind(s, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ESP_LOGE(TAG, "DNS: can't listen on port 53");
        vTaskDelete(NULL);
    }
    const uint8_t ip[4] = { 192, 168, 4, 1 };
    uint8_t *q = heap_caps_malloc(512, MALLOC_CAP_SPIRAM), *a = heap_caps_malloc(600, MALLOC_CAP_SPIRAM);
    if (!q || !a) vTaskDelete(NULL);
    for (;;) {
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        int n = recvfrom(s, q, 512, 0, (struct sockaddr *)&from, &fl);
        if (n <= 0) continue;
        size_t len = dns_reply(q, (size_t)n, ip, a, 600);
        if (len) sendto(s, a, len, 0, (struct sockaddr *)&from, fl);
    }
}

/* --- the setup page --------------------------------------------------------------- */
static const char PAGE_TOP[] =
    "<!doctype html><html><head><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>Plane Radar setup</title><style>"
    "body{font-family:system-ui,sans-serif;background:#0b1220;color:#eee;margin:0;padding:1.2rem;max-width:30rem}"
    "h1{font-size:1.5rem}label{display:block;margin:1rem 0 .3rem;font-weight:700}"
    "select,input{width:100%;font-size:1.1rem;padding:.6rem;border-radius:.5rem;border:1px solid #456;background:#152238;color:#fff;box-sizing:border-box}"
    "button{margin-top:1.2rem;width:100%;font-size:1.2rem;padding:.8rem;border:0;border-radius:.6rem;background:#40e08a;color:#04140b;font-weight:800}"
    ".note{opacity:.75;font-size:.9rem}</style></head><body>"
    "<h1>&#9992; Plane Radar setup</h1><p>Which Wi-Fi should the radar use?</p>"
    "<form method=post action=/save><label for=n>Network</label><select id=n name=ssid>";
static const char PAGE_BOTTOM[] =
    "<option value=''>Other (type it below)</option></select>"
    "<label for=o>Other network name</label><input id=o name=other maxlength=32 autocapitalize=none>"
    "<label for=p>Password</label><input id=p name=pass type=password maxlength=63 autocapitalize=none>"
    "<label class=note><input type=checkbox style='width:auto' onclick=\"p.type=this.checked?'text':'password'\"> Show the password</label>"
    "<button>Save and connect</button></form>"
    "<p class=note>The password stays on the radar (in its memory), never in the code. "
    "Only 2.4 GHz networks work.</p></body></html>";

static esp_err_t page_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send_chunk(req, PAGE_TOP, HTTPD_RESP_USE_STRLEN);
    for (int i = 0; i < nets_n; i++) {
        char esc[100], line[320];
        html_escape(nets[i], esc, sizeof(esc));
        int bars = nets_rssi[i] > -55 ? 4 : nets_rssi[i] > -67 ? 3 : nets_rssi[i] > -75 ? 2 : 1;
        snprintf(line, sizeof(line), "<option value=\"%s\">%s (%.*s)</option>", esc, esc, bars, "****");
        httpd_resp_send_chunk(req, line, HTTPD_RESP_USE_STRLEN);
    }
    httpd_resp_send_chunk(req, PAGE_BOTTOM, HTTPD_RESP_USE_STRLEN);
    return httpd_resp_send_chunk(req, NULL, 0);
}

static void restart_cb(void *arg) { esp_restart(); }

static esp_err_t save_post(httpd_req_t *req)
{
    char body[400] = "";
    int got = 0;
    if (req->content_len >= sizeof(body)) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Too long");
    while (got < (int)req->content_len) {
        int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r <= 0) return ESP_FAIL;
        got += r;
    }
    body[got] = '\0';
    char ssid[33] = "", other[33] = "", pass[64] = "";
    form_get(body, "ssid", ssid, sizeof(ssid));
    form_get(body, "other", other, sizeof(other));
    form_get(body, "pass", pass, sizeof(pass));
    if (other[0]) strlcpy(ssid, other, sizeof(ssid));        /* typed name wins */
    const char *problem = !ssid[0] ? "Please choose or type a network."
                        : (pass[0] && strlen(pass) < 8) ? "A Wi-Fi password has at least 8 characters." : NULL;
    httpd_resp_set_type(req, "text/html");
    char page[700], esc[100];
    html_escape(ssid, esc, sizeof(esc));
    if (problem) {
        snprintf(page, sizeof(page), "<!doctype html><meta name=viewport content='width=device-width'>"
                 "<body style='font-family:sans-serif;background:#0b1220;color:#eee;padding:1.2rem'>"
                 "<h2>Not saved</h2><p>%s</p><p><a style='color:#40e08a' href=/>Back</a></p>", problem);
        return httpd_resp_sendstr(req, page);
    }
    wifi_creds_save(ssid, pass);
    snprintf(page, sizeof(page), "<!doctype html><meta name=viewport content='width=device-width'>"
             "<body style='font-family:sans-serif;background:#0b1220;color:#eee;padding:1.2rem'>"
             "<h2>&#10003; Saved</h2><p>The radar restarts now and joins <b>%s</b>.</p>"
             "<p>You can switch your phone back to your normal Wi-Fi. If the radar can't join, "
             "hold Settings &gt; Wi-Fi setup to try again.</p>", esc);
    httpd_resp_sendstr(req, page);
    static esp_timer_handle_t t;                              /* let the page reach the phone first */
    const esp_timer_create_args_t args = { .callback = restart_cb, .name = "restart" };
    if (esp_timer_create(&args, &t) == ESP_OK) esp_timer_start_once(t, 3000000);
    return ESP_OK;
}

/* Any other address (phones test /generate_204, /hotspot-detect.html ...):
 * send them to the setup page. That's what makes the page pop up.        */
static esp_err_t redirect(httpd_req_t *req, httpd_err_code_t err)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    return httpd_resp_send(req, "Redirect", HTTPD_RESP_USE_STRLEN);
}

static void scan(void)
{
    wifi_scan_config_t sc = { .show_hidden = false };
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) return;     /* about 2 s */
    uint16_t n = 30;
    wifi_ap_record_t *recs = heap_caps_malloc(30 * sizeof(wifi_ap_record_t), MALLOC_CAP_SPIRAM);
    if (!recs || esp_wifi_scan_get_ap_records(&n, recs) != ESP_OK) { free(recs); return; }
    nets_n = 0;
    for (int i = 0; i < n && nets_n < MAX_NETS; i++) {        /* sorted strongest first already */
        if (!recs[i].ssid[0]) continue;
        bool dup = false;
        for (int j = 0; j < nets_n && !dup; j++) dup = strcmp(nets[j], (char *)recs[i].ssid) == 0;
        if (dup) continue;
        strlcpy(nets[nets_n], (char *)recs[i].ssid, sizeof(nets[0]));
        nets_rssi[nets_n++] = recs[i].rssi;
    }
    free(recs);
    ESP_LOGI(TAG, "Found %d Wi-Fi networks", nets_n);
}

void portal_start(void)
{
    snprintf(ap_pass, sizeof(ap_pass), "%08" PRIu32, esp_random() % 100000000);
    nets = heap_caps_calloc(MAX_NETS, sizeof(*nets), MALLOC_CAP_SPIRAM);
    nets_rssi = heap_caps_calloc(MAX_NETS, 1, MALLOC_CAP_SPIRAM);
    if (!nets || !nets_rssi) { ESP_LOGE(TAG, "No PSRAM"); return; }
    esp_netif_create_default_wifi_ap();
    wifi_config_t ap = { .ap = { .ssid = AP_SSID, .ssid_len = sizeof(AP_SSID) - 1, .channel = 1,
                                 .max_connection = 2, .authmode = WIFI_AUTH_WPA2_PSK } };
    strlcpy((char *)ap.ap.password, ap_pass, sizeof(ap.ap.password));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));      /* AP for the phone, STA for the scan */
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    ESP_ERROR_CHECK(esp_wifi_start());
    scan();
    ESP_LOGI(TAG, "Setup network \"%s\" is up: join it, then open http://192.168.4.1", AP_SSID);

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;      /* its stack in PSRAM */
    cfg.max_open_sockets = 4;
    cfg.lru_purge_enable = true;                              /* phones open many connections */
    httpd_handle_t server = NULL;
    if (httpd_start(&server, &cfg) != ESP_OK) { ESP_LOGE(TAG, "Web server didn't start"); return; }
    const httpd_uri_t get = { .uri = "/", .method = HTTP_GET, .handler = page_get };
    const httpd_uri_t post = { .uri = "/save", .method = HTTP_POST, .handler = save_post };
    httpd_register_uri_handler(server, &get);
    httpd_register_uri_handler(server, &post);
    httpd_register_err_handler(server, HTTPD_404_NOT_FOUND, redirect);
    xTaskCreatePinnedToCoreWithCaps(dns_task, "dns", 4096, NULL, 4, NULL, tskNO_AFFINITY, MALLOC_CAP_SPIRAM);
}
