#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 2 ]]; then
    echo "Usage: bash scripts/package.sh <native release build> <output directory>" >&2
    exit 2
fi

build=$(cd -- "$1" && pwd)
mkdir -p -- "$2"
output=$(cd -- "$2" && pwd)
root=$(git -C "$(dirname -- "$0")" rev-parse --show-toplevel)
stage=$(mktemp -d "$build/package.XXXXXXXX")
trap 'rm -r -- "$stage"' EXIT

runtime="ArchiveDB-$(uname -s)-$(uname -m).tar.gz"
source_zip=ArchiveDB-source.zip
cmake --install "$build" --config Release --prefix "$stage/ArchiveDB"
tar -C "$stage" -czf "$stage/$runtime" ArchiveDB
git -C "$root" archive --format=zip --output="$stage/$source_zip" HEAD
(
    cd -- "$stage"
    sha256sum "$runtime" "$source_zip" > SHA256SUMS
)
mv -- "$stage/$runtime" "$stage/$source_zip" "$stage/SHA256SUMS" "$output/"
