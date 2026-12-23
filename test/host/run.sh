#!/bin/sh
# Host tests: the recovery logic, then the whole main.cpp, against a simulated
# heat pump. Needs a C++17 compiler ($CXX) and the libraries PlatformIO fetched
# (`pio run` once).
set -e
cd "$(dirname "$0")/../.."
LIB=.pio/libdeps/pico_w
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
for t in test_recovery test_main; do
  # The shims come first so that test/host/shim/secrets.h wins over the real one.
  ${CXX:-c++} -std=gnu++17 -g -w -fsanitize=undefined -DARDUINO=10800 \
    -DARDUINOJSON_ENABLE_PROGMEM=0 -DARDUINOJSON_ENABLE_ARDUINO_STREAM=0 -DARDUINOJSON_ENABLE_ARDUINO_PRINT=0 \
    -Itest/host/shim -Itest/host -Iinclude -I"$LIB/HeatPump/src" -I"$LIB/ArduinoJson/src" \
    test/host/$t.cpp "$LIB/HeatPump/src/HeatPump.cpp" -o "$OUT/$t"
  echo "== $t"
  "$OUT/$t"
done
