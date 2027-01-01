#!/bin/sh
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
mkdir -p "$HERE/bin"

if command -v docker >/dev/null 2>&1; then
    docker run --rm --platform linux/arm64 \
        -v "$HERE":/w -w /w arm64v8/alpine:3.20 \
        sh -c '
            set -eu
            apk add --no-cache build-base linux-headers >/dev/null 2>&1
            gcc -O2 -static -pthread -o bin/rsrc_exploit src/rsrc_exploit.c
            gcc -O2 -static -o bin/iowq_oracle src/iowq_oracle.c
            gcc -O2 -static -o bin/rootpayload src/rootpayload.c
            gcc -O2 -static -o bin/su src/su.c
        '
else
    echo "docker not found; using local aarch64-linux-gnu-gcc" >&2
    CC=${CC:-aarch64-linux-gnu-gcc}
    "$CC" -O2 -static -pthread -o "$HERE/bin/rsrc_exploit" "$HERE/src/rsrc_exploit.c"
    "$CC" -O2 -static -o "$HERE/bin/iowq_oracle" "$HERE/src/iowq_oracle.c"
    "$CC" -O2 -static -o "$HERE/bin/rootpayload" "$HERE/src/rootpayload.c"
    "$CC" -O2 -static -o "$HERE/bin/su" "$HERE/src/su.c"
fi

ls -l "$HERE/bin"
