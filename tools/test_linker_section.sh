#!/bin/sh
# Host check: guest linker selects a config section and resolves APEX/system_ext libs.
set -eu
ROOT=${FLYDROID_ROOT:-/tmp/fw/guest/root}
LINKER=$ROOT/apex/com.android.runtime/bin/linker64
if [ ! -x "$LINKER" ] && [ -f "$LINKER" ]; then chmod +x "$LINKER"; fi
if [ ! -f "$LINKER" ]; then
  echo "guest linker missing" >&2
  exit 1
fi
if ! command -v qemu-aarch64 >/dev/null; then
  echo "qemu-aarch64 missing" >&2
  exit 1
fi
# Config must name this host root so a realpath under the extract still matches dir.*.
grep -q "dir.system = $ROOT/system/bin/" "$ROOT/linkerconfig/ld.config.txt"
OUT=$(mktemp)
ERR=$(mktemp)
qemu-aarch64 -L "$ROOT" \
  -E LD_LIBRARY_PATH=/apex/com.android.runtime/lib64/bionic:/apex/com.android.runtime/lib64 \
  -E LD_CONFIG_FILE=/linkerconfig/ld.config.txt \
  -E LD_DEBUG=all \
  "$LINKER" --list /system/bin/surfaceflinger >"$OUT" 2>"$ERR" || true
if ! grep -q 'Using config section "system"' "$ERR"; then
  echo "guest linker did not select the system section" >&2
  cat "$ERR" >&2
  exit 1
fi
if grep -q 'using default configuration' "$ERR"; then
  echo "guest linker rejected ld.config.txt" >&2
  grep 'using default configuration' "$ERR" >&2
  exit 1
fi
if ! grep -q 'libdisplayconfig.system.qti.so =>' "$OUT"; then
  echo "surfaceflinger did not resolve libdisplayconfig.system.qti.so" >&2
  cat "$ERR" >&2
  exit 1
fi
qemu-aarch64 -L "$ROOT" \
  -E LD_LIBRARY_PATH=/apex/com.android.runtime/lib64/bionic:/apex/com.android.runtime/lib64 \
  -E LD_CONFIG_FILE="$ROOT/linkerconfig/ld.config.txt" \
  "$LINKER" --list /system/bin/bootanimation >"$OUT" 2>"$ERR" || true
if ! grep -q 'libandroidicu.so =>' "$OUT"; then
  echo "bootanimation did not resolve libandroidicu.so" >&2
  cat "$ERR" >&2
  exit 1
fi
qemu-aarch64 -L "$ROOT" \
  -E LD_LIBRARY_PATH=/apex/com.android.runtime/lib64/bionic:/apex/com.android.runtime/lib64 \
  -E LD_CONFIG_FILE="$ROOT/linkerconfig/ld.config.txt" \
  "$LINKER" --list /system/bin/app_process64 >"$OUT" 2>"$ERR" || true
if ! grep -q 'libnativeloader.so =>' "$OUT"; then
  echo "app_process64 did not resolve libnativeloader.so" >&2
  cat "$ERR" >&2
  exit 1
fi
grep 'Using config section' "$ERR" | head -1
# Fallback that must work even when ld.config.txt is absent and the linker
# stays in the default namespace. qemu needs the bionic path to start linker64.
CFG="$ROOT/linkerconfig/ld.config.txt"
mv "$CFG" "$CFG.bak"
restore_cfg() { mv "$CFG.bak" "$CFG"; }
trap restore_cfg EXIT
LD_PATH="/apex/com.android.runtime/lib64/bionic:/apex/com.android.runtime/lib64:/system/lib64:/system_ext/lib64:/product/lib64:/vendor/lib64:/odm/lib64"
for d in "$ROOT"/apex/*/lib64; do
  [ -d "$d" ] || continue
  name=${d#"$ROOT"}
  LD_PATH="$LD_PATH:$name"
done
qemu-aarch64 -L "$ROOT" \
  -E LD_LIBRARY_PATH="$LD_PATH" \
  "$LINKER" --list /system/bin/surfaceflinger >"$OUT" 2>"$ERR" || true
if ! grep -q 'libdisplayconfig.system.qti.so =>' "$OUT"; then
  echo "LD_LIBRARY_PATH fallback did not resolve libdisplayconfig.system.qti.so" >&2
  cat "$ERR" >&2
  exit 1
fi
qemu-aarch64 -L "$ROOT" \
  -E LD_LIBRARY_PATH="$LD_PATH" \
  "$LINKER" --list /system/bin/bootanimation >"$OUT" 2>"$ERR" || true
if ! grep -q 'libandroidicu.so =>' "$OUT"; then
  echo "LD_LIBRARY_PATH fallback did not resolve libandroidicu.so" >&2
  cat "$ERR" >&2
  exit 1
fi
qemu-aarch64 -L "$ROOT" \
  -E LD_LIBRARY_PATH="$LD_PATH" \
  "$LINKER" --list /system/bin/app_process64 >"$OUT" 2>"$ERR" || true
if ! grep -q 'libnativeloader.so =>' "$OUT"; then
  echo "LD_LIBRARY_PATH fallback did not resolve libnativeloader.so" >&2
  cat "$ERR" >&2
  exit 1
fi
restore_cfg
trap - EXIT
test -r "$ROOT/linkerconfig/ld.config.txt"
mode=$(stat -c %a "$ROOT/linkerconfig/ld.config.txt")
case "$mode" in
  *4|*5|*6|*7) ;;
  *) echo "ld.config.txt is not world-readable: $mode" >&2; exit 1 ;;
esac
echo "linker section host test ok"
