#!/bin/sh
# usage: ./upload-ota.sh <ip>   (run idf.py build first)
cd "$(dirname "$0")" || exit 1
key=$(sed -n 's/^#define OTAKEY "\(.*\)".*/\1/p' main/config.h)
exec python3 tools/espota.py -i "$1" -p 3232 -a "$key" -f build/leds.bin
