#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.."
test_binary="$(mktemp "${TMPDIR:-/tmp}/lumadrive-mesh.XXXXXX")"
trap 'rm -f -- "$test_binary"' EXIT
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -Wno-unused-parameter \
  -DGPIO_INTR_DISABLE=0 -I test/test_mesh_interop/stubs -I test/test_matrix_runtime/stubs \
  -I test/test_animation_trigger_table/stubs -I src -I generated -I .pio/libdeps/esp32dev/Nanopb \
  test/test_mesh_interop/test_main.cpp src/mesh_interop/mesh_interop.cpp \
  src/mesh_interop/mesh_interop_frame/mesh_interop_frame.cpp \
  src/mesh_interop/mesh_interop_frame/impl/*.cpp \
  src/master_clock_manager/master_clock_manager.cpp -o "$test_binary"
"$test_binary" 16
"$test_binary" 4
"$test_binary" 4 pressed
"$test_binary" 34
"$test_binary" 255
