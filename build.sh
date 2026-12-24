#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Tenno6
# Build out/gta6gps-emma.elf. Needs ps5-payload-sdk (PS5_PAYLOAD_SDK), rows7d.bin (see README).
set -euo pipefail
cd "$(dirname "$0")"
: "${PS5_PAYLOAD_SDK:?set PS5_PAYLOAD_SDK to your ps5-payload-sdk folder}"
rm -f out/embed.h
make -s embed
"$PS5_PAYLOAD_SDK/bin/prospero-clang" -std=c99 -Wall -Wextra -Werror -O2 -ffp-contract=off \
    -Wno-unused-command-line-argument -Wno-unreachable-code-generic-assoc \
    -Iout -Isrc -Inavcore -I"$PS5_PAYLOAD_SDK/target/include" \
    src/main.c src/ps5dbg.c src/voice.c src/reads.c src/log.c src/mapgen.c src/bizgen.c src/plat_ps5.c navcore/*.c -o out/gta6gps-emma.elf
"$PS5_PAYLOAD_SDK/bin/prospero-strip" out/gta6gps-emma.elf
sha256sum out/gta6gps-emma.elf
