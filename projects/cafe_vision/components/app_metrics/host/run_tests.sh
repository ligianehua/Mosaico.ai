#!/usr/bin/env bash
# Build and run the app_metrics host tests with the system C compiler.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
out="${here}/../../../build-sim/app_metrics_tests"
mkdir -p "$out"
cc -std=c11 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined \
    -I"${here}/../include" "${here}/../app_metrics.c" "${here}/test_metrics.c" -o "${out}/test_metrics"
"${out}/test_metrics"
