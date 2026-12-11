#!/usr/bin/env bash
#
# firmware-43430.sh - TaishanPi 1M (RK3566) only: put the AP6212's Wi-Fi
# firmware and Bluetooth patchram onto a WinPE stick, so deploy-windows.cmd
# can copy them into the Windows it installs (WinPE has no network and no
# PowerShell, so install-firmware.ps1 cannot run there).
#
# The files are Broadcom/Cypress firmware and AMPAK board data. This
# repository does not ship them. This script downloads them from the pinned
# armbian/firmware commit install-firmware.ps1 -Chip 43430 uses, checks each
# SHA-256 and size (the same values), and writes <stick>/woa-firmware/brcm.
# Files already there with the right hash are kept.
#
# Usage: bash tools/woa-deploy/firmware-43430.sh /path/to/mounted/stick
# Needs: curl, sha256sum.
#
# Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

A='https://raw.githubusercontent.com/armbian/firmware/db8cc456dad5ad511b04f8a5130acda392cad20b'
# name  url  size  sha256
FILES="
brcmfmac43430-sdio.bin      $A/brcm/brcmfmac43430-sdio.bin       419798 93f3c40c94340c29a40714cb04e3e89974870fcae42a844b8a4544750159f40d
brcmfmac43430-sdio.clm_blob $A/brcm/brcmfmac43430-sdio.clm_blob  4733   3376b9c9b32d16bf762e21c7fafb665365070ae240d092498d0d1987c22022aa
brcmfmac43430-sdio.txt      $A/brcm/brcmfmac43430-sdio.txt       902    f7ab3c146da63cd41ab3bc3b07b748704b606372b36930652eef3a1507ae8d99
BCM43430A1.hcd              $A/ap6212/bcm43438a1.hcd             33376  d396912aa4efa7e0ea93dc6b63b1088619b59676ab53404d14fe79f5c71a5da0
"

die() { echo "ERROR: $*" >&2; exit 1; }

STICK="${1:-}"
[ -n "$STICK" ] || die "usage: $0 /path/to/mounted/stick"
[ -d "$STICK" ] || die "$STICK is not a directory"
for t in curl sha256sum; do
  command -v "$t" >/dev/null || die "$t missing"
done

DEST="$STICK/woa-firmware/brcm"
mkdir -p "$DEST"
while read -r name url size sha; do
  [ -n "$name" ] || continue
  out="$DEST/$name"
  if [ -f "$out" ] && [ "$(stat -c%s "$out")" = "$size" ] && \
     [ "$(sha256sum "$out" | cut -d' ' -f1)" = "$sha" ]; then
    echo "$name is already in place (SHA-256 ok)"
    continue
  fi
  echo "Downloading $url"
  curl -fsSL --retry 3 -o "$out.part" "$url"
  got=$(sha256sum "$out.part" | cut -d' ' -f1)
  gsize=$(stat -c%s "$out.part")
  if [ "$got" != "$sha" ] || [ "$gsize" != "$size" ]; then
    rm -f "$out.part"
    die "$name does not match: SHA-256 $got, $gsize bytes"
  fi
  mv "$out.part" "$out"
  echo "Saved $name (SHA-256 ok)"
done <<< "$FILES"
echo "Done: $DEST. deploy-windows.cmd copies these into the installed Windows."
