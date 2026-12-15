/*
 * Mom's Radar · portal.h: Wi-Fi setup from a phone. From Plane Radar 1.0
 * (ticket 19); the network is called "Radar-Setup" here.
 *
 * With no Wi-Fi saved, the radar makes its own network, "Radar-Setup"
 * (a password shown on its screen, new each time), and becomes a "captive
 * portal": whatever address a phone asks for, it gets the radar's setup page
 * (a tiny DNS server answers every name with 192.168.4.1). Pick your Wi-Fi,
 * type its password, Save: it's kept in NVS and the radar restarts and joins.
 * The Wi-Fi name and password are never in the code or in Git again.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>

/* The saved Wi-Fi (NVS "wssid", "wpass"). false if none saved. */
bool wifi_creds_load(char *ssid, size_t ssid_len, char *pass, size_t pass_len);
void wifi_creds_save(const char *ssid, const char *pass);
bool wifi_creds_ever_saved(void);               /* false only on a board never set up */

/* Start setup mode. Call after esp_netif_init(), the default event loop and
 * esp_wifi_init(). Runs until a Wi-Fi is saved; then the board restarts.  */
void portal_start(void);

/* For the screen: the setup network's name and password. */
const char *portal_ssid(void);
const char *portal_password(void);
