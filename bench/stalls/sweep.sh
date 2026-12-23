#!/bin/sh
# Held-out study. Usage: sweep.sh PRIRODA_STALLS OUT_DIR [JOBS]
# Development used other seeds. These start at 8000001 and were first used
# after rule 2 was settled. The earlier run in evidence/stalls/held-out used
# 7000001 and the older rule.
set -eu
tool=$1
out=$2
jobs=${3:-3}
mkdir -p "$out"
list() {
    for arch in arm64 x86_64; do
        for density in 60 80 95; do
            for order in "drift 8" "drift 64" "drift 512" "shuffle 0"; do
                echo "$arch 1000 $density $order 0 8000001 100"
            done
        done
        # The sizes most real windows have.
        for sites in 10 30 100; do
            for density in 60 95; do
                for order in "drift 8" "drift 64"; do
                    echo "$arch $sites $density $order 0 8000001 1000"
                done
            done
        done
        echo "$arch 300 80 drift 64 0 8000001 300"
        echo "$arch 3000 80 drift 64 0 8000001 30"
        for order in "drift 64" "drift 512" "shuffle 0"; do
            for endless in 10 30; do
                echo "$arch 1000 80 $order $endless 8000001 100"
            done
        done
    done
}
list | xargs -P "$jobs" -L 1 sh -c \
    'tool=$1; out=$2; shift 2; "$tool" "$@" > "$out/$(echo "$*" | tr " " "-").txt"' run "$tool" "$out"
