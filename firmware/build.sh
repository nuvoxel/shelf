#!/usr/bin/env bash
# Builds the bay boards' firmware, then the controller's with that inside it.
# Needs PlatformIO and ESP-IDF v5.5 (source its export.sh first). See README.md.
set -euo pipefail
cd "$(dirname "$0")"
command -v idf.py >/dev/null || { echo "Run ESP-IDF's export.sh first." >&2; exit 1; }
pio run -d bay
cd controller
[ -f sdkconfig ] || idf.py set-target esp32p4
idf.py build
