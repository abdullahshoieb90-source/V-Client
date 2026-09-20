#!/bin/sh
# Builds and runs the AutoArmor host regression test with the host compiler:
# the real module translation unit plus the fake game in
# tests/autoarmor_host_test.cpp. No Android toolchain is needed.
#
#   sh app/src/main/cpp/vmods/tests/run.sh
set -e

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
vmods=$(CDPATH= cd -- "$here/.." && pwd)
cpp=$(CDPATH= cd -- "$vmods/.." && pwd)
out=${TMPDIR:-/tmp}/autoarmor_host_test

# nlohmann/json comes from the preloader's FetchContent step in a real build;
# point JSON_INCLUDE at a checkout of the single-header release to override the
# download cache this script keeps under $TMPDIR.
json_include=${JSON_INCLUDE:-}
if [ -z "$json_include" ]; then
    json_include=$(CDPATH= cd -- "${TMPDIR:-/tmp}" && pwd)/vmods-host-deps
    if [ ! -f "$json_include/nlohmann/json.hpp" ]; then
        echo "nlohmann/json.hpp not found in $json_include" >&2
        echo "set JSON_INCLUDE to a directory that holds nlohmann/json.hpp" >&2
        exit 1
    fi
fi

g++ -std=c++20 -g -Wall -Wextra -Wno-unused-parameter \
    -I "$vmods/include" -I "$vmods/src" -I "$cpp/preloader/include" \
    -I "$here/stubs" -I "$json_include" \
    "$vmods/src/modules/player/autoarmor.cpp" "$here/autoarmor_host_test.cpp" \
    -o "$out"

"$out"
