#!/usr/bin/env bash
set -euo pipefail

CXX="${CXX:-g++}"
OUT_DIR="build/host-tests"
mkdir -p "$OUT_DIR"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Werror -pedantic \
  -Isource tests/mixer_dsp_test.cpp -o "$OUT_DIR/mixer_dsp_test"
"$OUT_DIR/mixer_dsp_test"
