#!/system/bin/sh
# Speaker sound profile manager for gbOS86 (dras DSP: biquad EQ + 3-band DRC).
# Automatically selects model-specific tuning (e.g. dsp_xps9350_<profile>.ini on Dell XPS 13 9350,
# or dsp_<profile>.ini on Surface Laptop 7 / generic laptops).
# Usage (root):  sh /postinstall/gbos/audio/audio-profile.sh flat|balanced|bass|vocal|apply|status
#   flat      no processing (raw uncorrected sound)
#   balanced  warmer lows, clearer vocals, tamed chassis resonance, crisp highs (default on XPS 13 9350)
#   bass      stronger low-end punch
#   vocal     speech / podcasts / video calls
G=/postinstall/gbos
[ -d "$G" ] || G=/dev/gbos-rw/stick/gbos
S=$G/surface
T=$G/audio/gbos-hda-pch            # template dir: copied into the generated card config at every boot
L=/vendor/etc/audio/gbos-gen       # live config used by the dras audio HAL
P=$G/audio/dsp
[ -d "$P" ] || P=$S/dsp
PROD=$(cat /sys/class/dmi/id/product_name 2>/dev/null)
BOARD=$(cat /sys/class/dmi/id/board_name 2>/dev/null)
PREFIX="dsp_"
DEF_PROF="bass"
if [ "$PROD" = "XPS 13 9350" ] || [ "$BOARD" = "0XPT8R" ]; then
  PREFIX="dsp_xps9350_"
  DEF_PROF="balanced"
  CUR=$G/audio/speaker_profile
else
  CUR=$S/speaker_profile
fi
want=${1:-apply}
# /postinstall is read-only in Android (hook.sh gbos_postinstall_lockdown). This script writes the stick (speaker_profile, the dsp.ini
# template), so it re-runs itself in a mount namespace of its own where /postinstall is writable; apps never see it writable.
if [ "$want" != status ] && [ -z "$GBOS_STICK_RW" ] && grep -q '^[^ ]* /postinstall [^ ]* ro[, ]' /proc/mounts 2>/dev/null; then
  exec env GBOS_STICK_RW=1 unshare -m /system/bin/sh -c 'mount -o remount,bind,rw /postinstall && exec /system/bin/sh "$0" "$@"' "$0" "$@"
fi
[ "$want" = status ] && { echo "profile: $(cat "$CUR" 2>/dev/null || echo "$DEF_PROF")"; ls -l $L/dsp.ini 2>&1; exit 0; }
[ "$want" = apply ] && want=$(cat "$CUR" 2>/dev/null || echo "$DEF_PROF")
case "$want" in flat|balanced|bass|vocal) ;; *) echo "unknown profile: $want"; exit 1;; esac
mkdir -p "$(dirname "$CUR")" 2>/dev/null
echo "$want" > "$CUR"
if [ "$want" = flat ]; then
  rm -f "$T/dsp.ini" "$L/dsp.ini"
else
  SRC="$P/${PREFIX}${want}.ini"
  [ -f "$SRC" ] || SRC="$P/dsp_${want}.ini"
  [ -f "$SRC" ] || { echo "missing $SRC"; exit 1; }
  cp -f "$SRC" "$T/dsp.ini"
  [ -d "$L" ] && { cp -f "$SRC" "$L/dsp.ini"; chmod 0644 "$L/dsp.ini"; }
fi
# Restart only the audio HAL (never touches the sound driver); skip when nothing is live yet
[ -d "$L" ] && [ "${2:-}" != norestart ] && setprop ctl.restart vendor.audio-hal-aidl
echo "speaker profile: $want (${PREFIX}${want}.ini)"
