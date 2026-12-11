#!/usr/bin/env bash
#
# ehci-3rdparty.sh - TaishanPi 1M (RK3566) only: put worproject's
# usbehci_nointerlocked driver onto a WinPE stick, so its USB 2.0 Type-A port
# works in WinPE and in the Windows deploy-windows.cmd installs.
#
# This repository does not ship that driver: it is a modified Microsoft
# binary. This script downloads it from worproject's GitHub release, checks
# its SHA-256, and then:
#   1. copies the package to <stick>/woa-drivers-3rdparty/usbehci_nointerlocked
#      (startnet.cmd and deploy-windows.cmd look for it there), and
#   2. edits <stick>/sources/boot.wim: puts the .sys into System32\drivers,
#      points the usbehci service at it, and adds the package under
#      X:\woa-boot\usbehci. Without this, WinPE started from that port cannot
#      see its own stick: usbehci is preloaded on a USB boot, so loading the
#      driver later only asks for a reboot.
#
# Usage: bash tools/woa-deploy/ehci-3rdparty.sh /path/to/mounted/stick [--yes]
# Needs: curl, unzip, sha256sum, wimlib-imagex (wimtools), hivexregedit
# (libhivex-bin). Windows: ehci-3rdparty.ps1.
#
set -euo pipefail

URL='https://github.com/worproject/Rockchip-Windows-Drivers/releases/download/v0.2/RkDrvPkg_ARM64_Release_v0.2_testsigned.zip'
SHA256='d95086a594b430de493727b4a18eb39312f5181e417c7f0e6f119a9baad35fc2'
PKG=usbehci_nointerlocked

die() { echo "ERROR: $*" >&2; exit 1; }

STICK="${1:-}"
[ -n "$STICK" ] || die "usage: $0 /path/to/mounted/stick [--yes]"
[ -f "$STICK/sources/boot.wim" ] || die "$STICK/sources/boot.wim not found"
for t in curl unzip sha256sum wimlib-imagex hivexregedit; do
  command -v "$t" >/dev/null || die "$t missing (apt install curl unzip wimtools libhivex-bin)"
done

cat <<EOF
This downloads a third-party driver that woa-rk3576 does not ship:
  what:  usbehci_nointerlocked (Microsoft's usbehci, patched by worproject)
  from:  $URL
  why:   the TaishanPi 1M USB 2.0 Type-A port crashes Windows 11 22H2/23H2
         with the inbox driver; Windows 11 24H2 and later do not need it.
It is test-signed, like the rest of this stick.
EOF
if [ "${2:-}" != "--yes" ]; then
  read -r -p "Download and add it? [y/N] " a
  [ "$a" = y ] || [ "$a" = Y ] || { echo "Skipped. Nothing was changed."; exit 0; }
fi

W="$(mktemp -d)"
trap 'rm -rf "$W"' EXIT
curl -fsSL -o "$W/pkg.zip" "$URL"
echo "$SHA256  $W/pkg.zip" | sha256sum -c --quiet - || die "SHA-256 mismatch; not using it"
unzip -q "$W/pkg.zip" "$PKG/*" -d "$W"
[ -f "$W/$PKG/$PKG.inf" ] && [ -f "$W/$PKG/$PKG.sys" ] || die "$PKG not in the zip"

mkdir -p "$STICK/woa-drivers-3rdparty"
rm -rf "${STICK:?}/woa-drivers-3rdparty/$PKG"
cp -r "$W/$PKG" "$STICK/woa-drivers-3rdparty/"

# boot.wim: the service's ImagePath (REG_EXPAND_SZ, UTF-16LE with its NUL).
wimlib-imagex extract "$STICK/sources/boot.wim" 1 /Windows/System32/config/SYSTEM \
  --dest-dir="$W" --no-acls >/dev/null
hex=$(printf '%s\0' "\\SystemRoot\\System32\\drivers\\$PKG.sys" | iconv -t UTF-16LE |
      od -An -v -tx1 | tr -s ' \n' ',' | sed 's/^,//; s/,$//')
printf 'Windows Registry Editor Version 5.00\n\n[HKEY_LOCAL_MACHINE\\SYSTEM\\ControlSet001\\Services\\usbehci]\n"ImagePath"=hex(2):%s\n' \
  "$hex" > "$W/ip.reg"
hivexregedit --merge --prefix 'HKEY_LOCAL_MACHINE\SYSTEM' "$W/SYSTEM" "$W/ip.reg"

wimlib-imagex update "$STICK/sources/boot.wim" 1 >/dev/null <<EOF
add '$W/$PKG/$PKG.sys' '/Windows/System32/drivers/$PKG.sys'
add '$W/SYSTEM' '/Windows/System32/config/SYSTEM'
add '$W/$PKG' '/woa-boot/usbehci'
EOF
sync
echo "Done: $STICK/woa-drivers-3rdparty/$PKG and sources/boot.wim updated."
