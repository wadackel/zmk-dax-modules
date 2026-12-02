#!/usr/bin/env bash
# Builds the speed curve and its tests for the host and runs them.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT

"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -o "$out/test_curve" \
  "$root/src/pointer/curve.c" \
  "$root/tests/curve/test_curve.c" \
  -lm
"$out/test_curve"
