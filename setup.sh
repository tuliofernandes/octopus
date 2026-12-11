#!/bin/sh
set -eu

if [ "$#" -ne 0 ]; then
    printf 'Usage: %s\n' "$0" >&2
    exit 2
fi

CDPATH= cd -- "$(dirname -- "$0")"
mkdir -p models

verify() {
    printf '%s  %s\n' "$1" "$2" | sha256sum --check --status
}

download_model() (
    repository=$1
    revision=$2
    filename=$3
    checksum=$4
    destination="models/$filename"

    if [ -e "$destination" ] || [ -L "$destination" ]; then
        if verify "$checksum" "$destination"; then
            printf 'Already verified: %s\n' "$destination"
            exit 0
        fi
        printf 'SHA-256 mismatch for %s. Move it aside and rerun setup.\n' "$destination" >&2
        exit 1
    fi

    temporary=$(mktemp "models/.$filename.XXXXXX")
    trap 'rm -f -- "$temporary"' EXIT
    trap 'exit 1' HUP INT TERM

    printf 'Downloading %s\n' "$filename"
    curl --fail --location --show-error --retry 3 --output "$temporary" \
        "https://huggingface.co/$repository/resolve/$revision/$filename"

    if ! verify "$checksum" "$temporary"; then
        printf 'SHA-256 mismatch for downloaded %s\n' "$filename" >&2
        exit 1
    fi

    # Publish the verified file without replacing a concurrent download.
    if ! ln -T -- "$temporary" "$destination"; then
        verify "$checksum" "$destination" || exit 1
    fi
    printf 'Verified: %s\n' "$destination"
)

download_model unsloth/Qwen3.5-9B-GGUF 35708cb3ec5390d322c7cabb487d857033666c33 \
    Qwen3.5-9B-Q8_0.gguf 809626574d0cb43d4becfa56169980da2bb448f2299270f7be443cb89d0a6ae4
download_model unsloth/Qwen3.5-4B-GGUF 720bb031aae5488eae5d6a78768e6d826662b2ae \
    Qwen3.5-4B-Q4_K_M.gguf 00fe7986ff5f6b463e62455821146049db6f9313603938a70800d1fb69ef11a4
