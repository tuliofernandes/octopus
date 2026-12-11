#!/usr/bin/env bash
set -o pipefail

product_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd) || exit 2
runner="$product_root/build/test/octopus_gguf_baseline"

if command -v jq >/dev/null 2>&1; then
    "$runner" "$@" | jq --unbuffered .
else
    exec "$runner" "$@"
fi
