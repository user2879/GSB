#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
cmake --build build -j >/dev/null
./build/kb_gen data/demo_records.txt data/demo_roster.txt data/demo_lab.txt 5000 350 20261212
./build/kb_review data/demo_records.txt data/demo_roster.txt data/demo_report.txt data/demo_lab.txt
