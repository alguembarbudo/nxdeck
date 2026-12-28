#!/usr/bin/env bash
set -euo pipefail

CXX="${CXX:-g++}"
OUT_DIR="build/host-tests"
mkdir -p "$OUT_DIR"

for TEST in mixer_dsp spsc_ring audio_command pcm_stream_buffer session_registry; do
  "$CXX" -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -pthread \
    -Isource "tests/${TEST}_test.cpp" -o "$OUT_DIR/${TEST}_test"
  "$OUT_DIR/${TEST}_test"
done
