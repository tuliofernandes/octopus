#!/bin/sh
set -eu

checkout=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P)
exec python3 "$checkout/scripts/start_octopus.py" "$checkout" "$@"
