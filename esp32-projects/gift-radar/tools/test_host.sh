#!/bin/sh
# Mom's Radar: build and run the PC tests (needs gcc and ESP-IDF's cJSON).
#   sh tools/test_host.sh            (from the gift-radar folder)
set -e
cd "$(dirname "$0")/.."
CJSON="${IDF_PATH:?source ESP-IDF first}/components/json/cJSON"
mkdir -p build
gcc -std=gnu11 -Wall -Wextra -O1 -Imain -I"$CJSON" -o build/test_host \
    tools/test_host.c main/forecast_parse.c main/gary_track.c main/ogn_parse.c main/map.c main/map_data.c "$CJSON/cJSON.c" -lm
./build/test_host tools/fixtures
