#!/bin/sh
# Fetch the frozen android.hardware.radio.* AIDL (version 5) used by gen_aidl_tables.py.
# Source: LineageOS mirror of AOSP hardware/interfaces (Apache-2.0), branch lineage-24.0 (Android 17).
# Usage: sh fetch-aidl.sh [outdir]      default outdir: ./aidl-src (merged tree: android/hardware/radio/...)
set -e
OUT=${1:-"$(dirname "$0")/aidl-src"}
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
git clone -q --depth 1 --filter=blob:none --sparse -b lineage-24.0 https://github.com/LineageOS/android_hardware_interfaces "$T/hi"
(cd "$T/hi" && git sparse-checkout set radio/aidl/aidl_api)
mkdir -p "$OUT"
for p in "" .config .modem .sim .network .data .voice .messaging; do
  d="$T/hi/radio/aidl/aidl_api/android.hardware.radio$p/5"
  [ -d "$d" ] || { echo "missing $d" >&2; exit 1; }
  cp -r "$d/android" "$OUT/"
  [ -f "$d/.hash" ] && cp "$d/.hash" "$OUT/hash$p"
done
echo "AIDL V5 sources in $OUT"
