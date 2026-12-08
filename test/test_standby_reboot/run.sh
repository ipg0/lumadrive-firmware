#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.."
test_binary="$(mktemp "${TMPDIR:-/tmp}/lumadrive-standby-reboot.XXXXXX")"
trap 'rm -f -- "$test_binary"' EXIT
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -pedantic \
  -I test/test_standby_reboot/stubs -I test/test_matrix_runtime/stubs \
  -I test/test_animation_trigger_table/stubs -I src \
  test/test_standby_reboot/test_main.cpp src/standby_reboot/standby_reboot.cpp -o "$test_binary"
"$test_binary"
