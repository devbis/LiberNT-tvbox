#!/bin/sh
# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Link a test on macOS with every routine it lacks at address zero, as --unresolved-symbols=ignore-all does
# COPYRIGHT:   Copyright 2026 LiberNT
#
# darwinlink.sh <link command>
# dyld does not start a program that refers to a missing symbol, so the first link only finds out which are missing.

set -e
Output=
Previous=
for Argument in "$@"; do
    [ "$Previous" = -o ] && Output=$Argument
    Previous=$Argument
done

"$@"
nm -m "$Output" | sed -n 's/^.*(undefined).* external \([^ ]*\) (dynamically looked up)$/\1/p' | sort -u > "$Output.missing"
if [ -s "$Output.missing" ]; then
    sed 's/.*/.globl &\
& = 0/' "$Output.missing" > "$Output.missing.s"
    "$@" "$Output.missing.s"
fi
rm -f "$Output.missing" "$Output.missing.s"
