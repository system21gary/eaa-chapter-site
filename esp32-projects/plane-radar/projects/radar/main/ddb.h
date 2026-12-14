/*
 * ESP32 Plane Radar · ddb.h: who is this glider? The OGN Devices Database.
 * Ticket 17 (GJA-1024).
 *
 * Owners register their FLARM / OGN tracker in the DDB and choose:
 *   tracked=N     "don't show me": we NEVER put it on the screen
 *   identified=N  "don't name me": an unlabelled blip
 * Rules from the spec:
 *  - Only look up ids actually heard (never download the whole DDB: 4.9 MB).
 *  - Cache the answers (in PSRAM), including "not registered".
 *  - Until the DDB has answered, an aircraft is NOT shown (fail safe).
 */
#pragma once
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

#include "ogn_parse.h"           /* ogn_identity_t: what the DDB tells us */

typedef ogn_identity_t ddb_entry_t;

void ddb_start(EventGroupHandle_t net, EventBits_t online_bit);

/* What do we know about this address (6 hex digits)? Asks the DDB in the
 * background if we don't know yet (returns DDB_UNKNOWN meanwhile).        */
ddb_entry_t ddb_lookup(const char *address);
