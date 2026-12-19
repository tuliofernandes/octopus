#!/bin/sh
set -eu

if [ "$#" -ne 0 ]; then
    printf 'Usage: %s\n' "$0" >&2
    exit 2
fi

umask 022

CDPATH= cd -- "$(dirname -- "$0")"
rm -rf -- build

cmake --preset ci-ninja-debug -DBUILD_TESTING=OFF
exec cmake --build build --target octo octopusd
