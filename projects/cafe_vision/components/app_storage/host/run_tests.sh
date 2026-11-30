#!/usr/bin/env bash
# Build the AVI writer host test, write a sample file and validate it with Python's struct parser.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
out="${here}/../../../build-sim/app_storage_tests"
mkdir -p "$out"
cc -std=c11 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined \
    -I"${here}/../include" "${here}/../avi_writer.c" "${here}/test_avi_writer.c" -o "${out}/test_avi_writer"
"${out}/test_avi_writer" "${out}/sample.avi"
python3 -I "${here}/check_avi.py" "${out}/sample.avi"
