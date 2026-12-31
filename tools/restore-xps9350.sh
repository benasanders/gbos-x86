#!/system/bin/sh
# Re-applies Dell XPS 13 9350 customizations to GBOSSYS & GBOS_EFI after an upstream gbOS86 update.
# Safe & idempotent; run as root on the laptop:
#   su -c /data/gbos-localai/xps9350-persist/restore-xps9350.sh
set -e
P=/data/gbos-localai/xps9350-persist
M=/mnt/gbossys-restore
E=/mnt/gbosefi-restore
mkdir -p "$M" "$E"
mount -t vfat /dev/block/nvme0n1p2 "$M"
trap 'sync; umount "$M" 2>/dev/null || true; umount "$E" 2>/dev/null || true' EXIT

echo "[1/6] Restoring custom folders & binaries (ipu7hal, installer/bin, audio, localai, gbos_fp, gbos.cfg.default)..."
cp -af "$P/gbos-files/ipu7hal" "$M/gbos/"
mkdir -p "$M/gbos/installer/bin"
if [ -d "$P/gbos-files/installer/bin" ]; then
  cp -af "$P/gbos-files/installer/bin/." "$M/gbos/installer/bin/"
fi
[ -d "$P/gbos-files/bin" ] && cp -af "$P/gbos-files/bin" "$M/gbos/"
cp -af "$P/gbos-files/audio/." "$M/gbos/audio/"
cp -af "$P/gbos-files/localai/." "$M/gbos/localai/"
cp -af "$P/gbos-files/gbos_fp" "$M/gbos/gbos_fp"
[ -f "$P/gbos-files/gbos.cfg.default" ] && cp -af "$P/gbos-files/gbos.cfg.default" "$M/gbos/gbos.cfg.default"
if [ -f "$P/gbos-files/gbos.cfg" ] && ! grep -q '^TOUCHPAD_POINT_SCALE=' "$M/gbos/gbos.cfg" 2>/dev/null; then
  [ -f "$M/gbos/gbos.cfg" ] && cp -af "$M/gbos/gbos.cfg" "$M/gbos/gbos.cfg.before-restore"
  cp -af "$P/gbos-files/gbos.cfg" "$M/gbos/gbos.cfg"
fi

echo "[2/6] Restoring signed kernel #75 & modules (Secure Boot + NPU + IPU7 + USBIO + Xe2 HDR)..."
cp -af "$P/gbos-files/modules/lib/modules/6.18.21-gbos-whl" "$M/gbos/modules/lib/modules/"
if [ -f "$P/efi/BOOTX64.EFI.signed-75" ]; then
  mount -t vfat /dev/block/nvme0n1p1 "$E"
  cp -af "$P/efi/BOOTX64.EFI.signed-75" "$M/EFI/BOOT/BOOTX64.EFI"
  cp -af "$P/efi/BOOTX64.EFI.signed-75" "$E/EFI/BOOT/BOOTX64.EFI"
  sync
  umount "$E"
fi

echo "[3/6] Ensuring hook.sh & hwdetect.sh patches (Xe2 HDR, IPU7, scroll scale, /dev/gbos-idc, vold /data fstab, desks)..."
_need_hook=0
for _m in gbos_hdr_displayconfig gbos_ipu7_camera patch_inputflinger_scroll /dev/gbos-idc gbos_stage0_data_blk ro.gbos.default_desks; do
  grep -q "$_m" "$M/gbos/hook.sh" 2>/dev/null || { _need_hook=1; break; }
done
if [ "$_need_hook" = 1 ]; then
  cp -af "$P/gbos-files/hook.sh" "$M/gbos/hook.sh"
fi
if ! grep -q "snd-soc-rt1318-sdw" "$M/gbos/hwdetect.sh" 2>/dev/null; then
  cp -af "$P/gbos-files/hwdetect.sh" "$M/gbos/hwdetect.sh"
fi

echo "[4/6] Ensuring optimize.sh patches (Hybrid EAS, sound defaults, touchpad/desks, 15 s LPSS delay, kbd backlight, NPU)..."
_need_opt=0
for _m in gbos_hybrid_eas gbos_sound_defaults gbos_default_desks gbos_desk_anim lpss_delay_15s; do
  grep -q "$_m" "$M/gbos/optimize.sh" 2>/dev/null || { _need_opt=1; break; }
done
if [ "$_need_opt" = 1 ]; then
  cp -af "$P/gbos-files/optimize.sh" "$M/gbos/optimize.sh"
fi
if ! grep -q "dell::kbd_backlight" "$M/gbos/optimize.sh"; then
  cat << 'OPT1' >> "$M/gbos/optimize.sh"

if [ -f /sys/class/leds/dell::kbd_backlight/brightness ]; then
    chown root:root /sys/class/leds/dell::kbd_backlight/brightness 2>/dev/null
    chmod 0644 /sys/class/leds/dell::kbd_backlight/brightness 2>/dev/null
fi
OPT1
fi
if ! grep -q "/dev/accel/accel0" "$M/gbos/optimize.sh"; then
  cat << 'OPT2' >> "$M/gbos/optimize.sh"

for _npu in /dev/accel0 /dev/accel/accel0; do
    if [ -c "$_npu" ]; then
        chown system:system "$_npu" 2>/dev/null
        chmod 0666 "$_npu" 2>/dev/null
        chcon u:object_r:npu_device:s0 "$_npu" 2>/dev/null
    fi
done
OPT2
fi

echo "[5/6] Verifying LocalAI NPU runtime permissions..."
for _s in /data/gbos-localai/run-npu-server.sh /data/gbos-localai/models/run-llama.sh /data/gbos-localai/ovroot/usr/local/bin/ov_npu_server.py; do
  [ -f "$_s" ] && chmod 0755 "$_s"
done

echo "[6/6] Verifying shell syntax..."
sh -n "$M/gbos/hook.sh"
sh -n "$M/gbos/hwdetect.sh"
sh -n "$M/gbos/optimize.sh"
sh -n "$M/gbos/ipu7hal/ipu7-camera-bridge.sh"
[ -f "$M/gbos/installer/bin/desk-swipe.sh" ] && sh -n "$M/gbos/installer/bin/desk-swipe.sh"
sync
echo "RESTORE COMPLETE — reboot to activate."
