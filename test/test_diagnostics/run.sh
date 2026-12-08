#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.."
test_binary="$(mktemp "${TMPDIR:-/tmp}/lumadrive-diagnostics.XXXXXX")"
trap 'rm -f -- "$test_binary"' EXIT
nanopb_dir=.pio/libdeps/esp32dev/Nanopb
runtime_flags=()
if [[ "${DIAGNOSTICS_SANITIZE:-0}" == 1 ]]; then
  runtime_flags=(-fsanitize=address,undefined -fno-omit-frame-pointer)
fi
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -pthread -ffunction-sections -fdata-sections \
  "${runtime_flags[@]}" -Wl,--gc-sections \
  -I test/test_diagnostics/stubs -I test/test_mesh_interop/stubs \
  -I test/test_matrix_runtime/stubs -I test/test_animation_trigger_table/stubs \
  -I src -I generated -I "$nanopb_dir" \
  test/test_diagnostics/test_main.cpp src/diagnostics/core.cpp generated/mesh.pb.c \
  "$nanopb_dir/pb_common.c" "$nanopb_dir/pb_decode.c" "$nanopb_dir/pb_encode.c" -o "$test_binary"
"$test_binary"
