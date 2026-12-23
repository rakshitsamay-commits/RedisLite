#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
task=${1:-help}
shift || true
case "$task" in
 build) cmake --preset linux && cmake --build --preset linux -j4 ;;
 test) ctest --preset linux "$@" ;;
 server|client) exec "build/$task" "$@" ;;
 bench) python3 benchmarks/run.py build/server
        build/locks >results/latest/locks.csv
        if python3 -c 'import matplotlib' 2>/dev/null; then python3 benchmarks/plot.py; fi ;;
 dashboard) python3 dashboard/live.py "$@" ;;
 demo) python3 tests/demo.py build/server ;;
 *) echo 'Choose build, test, server, client, bench, dashboard or demo'; exit 2 ;;
esac
