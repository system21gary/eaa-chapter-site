/*
 * ESP32 Plane Radar · web_util.h: small, careful helpers for the web pages.
 * Ticket 19 (GJA-1026). Pure C: tested (and fuzzed) on a desktop, because
 * everything here reads text that arrives over the network.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Find 'key' in a form body ("ssid=My%20Wi-Fi&pass=..."), URL-decode its
 * value into 'out' (always ends with '\0', cut to fit). false if absent. */
bool form_get(const char *body, const char *key, char *out, size_t len);

/* Write 'in' into 'out' made safe for HTML ("<" -> "&lt;" ...). Cut to fit. */
void html_escape(const char *in, char *out, size_t len);

/* The captive portal's DNS: answer any question with 'ip' (4 bytes, e.g.
 * 192.168.4.1). 'q' is the request (qlen bytes). Writes the answer into
 * 'out' (up to 'max'); returns its length, or 0 to send nothing.         */
size_t dns_reply(const uint8_t *q, size_t qlen, const uint8_t ip[4], uint8_t *out, size_t max);
