#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
set -euo pipefail
: "${ROOT:?source tree}"
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
# The tail of space.inc uses kernel inode/BMAP types. Test the allocation
# record editor above it without replacing the implementation with a model.
sed '/^\/\* Walk the fork backwards\./,$d' "$ROOT/src/space.inc" > "$work/space-editor.inc"
cc -std=gnu17 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-omit-frame-pointer -O1 -I"$work" \
    "$ROOT/tests/dev14.12/space-capacity.c" -o "$work/space-capacity"
"$work/space-capacity"
