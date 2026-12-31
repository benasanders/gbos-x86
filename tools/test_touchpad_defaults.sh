#!/bin/sh
# Shell unit test of gbos_touchpad_defaults (usb/optimize.sh): tap dragging and the corner right click are turned on for every
# user only while unset, never over a choice made in Settings; TOUCHPAD_DEFAULTS=0 (ro.gbos.touchpad_defaults=0) does nothing.
#   sh tools/test_touchpad_defaults.sh
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
U=$HERE/../usb
T=$(mktemp -d "${TMPDIR:-/tmp}/tpdef.XXXXXX"); trap 'rm -rf "$T"' EXIT
sed -n '/^# --- touchpad defaults/,/^# --- end touchpad defaults ---/p' "$U/optimize.sh" > "$T/block.sh"
[ -s "$T/block.sh" ] || { echo "FAIL: marker block not found in optimize.sh"; exit 1; }
fails=0
KMSG=$T/kmsg
# fake Android tools: settings live in $T/s/<user>.<key>
PROP_TPD=
getprop() { [ "$1" = ro.gbos.touchpad_defaults ] && echo "$PROP_TPD"; }
pm() { printf 'Users:\n\tUserInfo{0:Owner:c13} running\n\tUserInfo{10:Alex:c13} running\n'; }
settings() { # settings get|put --user U system KEY [VALUE]
  f="$T/s/$3.$5"
  case "$1" in get) [ -f "$f" ] && cat "$f" || echo null;; put) echo "$6" > "$f";; esac
}
. "$T/block.sh"
check() { if eval "$2"; then echo "ok - $1"; else echo "FAIL: $1"; cat "$KMSG" 2>/dev/null; fails=$((fails+1)); fi; }
val() { cat "$T/s/$1.$2" 2>/dev/null || echo null; }
reset() { rm -rf "$T/s" "$KMSG"; mkdir -p "$T/s"; }

reset; PROP_TPD=; gbos_touchpad_defaults
check "unset settings are turned on for every user" '[ "$(val 0 touchpad_tap_dragging)$(val 10 touchpad_tap_dragging)$(val 0 touchpad_right_click_zone)$(val 10 touchpad_right_click_zone)" = 1111 ]'
check "one kmsg line names what was set" 'grep -q "^gbos-touchpad: defaults set: 0:touchpad_tap_dragging" "$KMSG"'
reset; echo 0 > "$T/s/10.touchpad_tap_dragging"; gbos_touchpad_defaults
check "a user's own choice (0) is kept" '[ "$(val 10 touchpad_tap_dragging)" = 0 ] && [ "$(val 10 touchpad_right_click_zone)" = 1 ]'
gbos_touchpad_defaults
check "a second run changes nothing" 'grep -q "none (already set)" "$KMSG"'
reset; PROP_TPD=0; gbos_touchpad_defaults
check "TOUCHPAD_DEFAULTS=0 leaves everything unset" '[ "$(val 0 touchpad_tap_dragging)$(val 10 touchpad_right_click_zone)" = nullnull ]'
check "hook.sh sets ro.gbos.touchpad_defaults=0 from TOUCHPAD_DEFAULTS=0" 'grep -q "TOUCHPAD_DEFAULTS:-1}\" = 0 \] && echo \"ro.gbos.touchpad_defaults=0\"" "$U/hook.sh"'
check "gbos.rc runs it at boot_completed and when user 10 is unlocked" 'grep -q "^    start gbos_touchpad$" "$U/hook.sh" && grep -A1 "^on property:sys.user.10.ce_available=true" "$U/hook.sh" | grep -q "start gbos_touchpad"'

# touchpad reassert, default desks, and desk switch animation blocks
for b in "touchpad reassert" "default desks" "desk switch animation"; do
  sed -n "/^# --- $b/,/^# --- end $b ---/p" "$U/optimize.sh" > "$T/$b.sh"
  [ -s "$T/$b.sh" ] || { echo "FAIL: '$b' block missing in optimize.sh"; exit 1; }
  . "$T/$b.sh"
done
CUR_USER=0; DESK_LIST="1001"
PROP_DESKS=; PROP_ANIM=
getprop() {
  case "$1" in
    ro.gbos.touchpad_defaults) echo "$PROP_TPD" ;;
    ro.gbos.default_desks) echo "$PROP_DESKS" ;;
    ro.gbos.desk_anim_stiffness) echo "$PROP_ANIM" ;;
  esac
}
setprop() { echo "$1=$2" >> "$T/props"; }
cmd() { [ "$1" = activity ] && [ "$2" = get-current-user ] && echo "$CUR_USER"; }
dumpsys() {
  if [ "$1" = input ]; then
    echo "      Pointer Accel Curve (20 reals): [0.0, 1.0, 3.500000, 0.0]"
  elif [ "$4" = WMShell ] && [ "$6" = getDeskIds ]; then
    echo "$DESK_LIST"
  elif [ "$4" = WMShell ] && [ "$6" = createDesk ]; then
    _next=$(( $(echo "$DESK_LIST" | tr ',' '\n' | tail -n 1) + 1 ))
    DESK_LIST="$DESK_LIST,$_next"
  fi
}

reset; PROP_TPD=; CUR_USER=10; echo 3 > "$T/s/10.touchpad_pointer_speed"; echo 0 > "$T/s/10.touchpad_tap_to_click"
GBOS_TP_REASSERT_SLEEP=0 gbos_touchpad_reassert
check "reassert steps user pointer speed, restores it, and mirrors tap-to-click to user 0" '[ "$(val 10 touchpad_pointer_speed)" = 3 ] && [ "$(val 0 touchpad_tap_to_click)" = 0 ] && grep -q "^gbos-touchpad: reassert user=10 speed=3 gain before=3.500000 after=3.500000$" "$KMSG"'
reset; PROP_TPD=0; echo 3 > "$T/s/0.touchpad_pointer_speed"
GBOS_TP_REASSERT_SLEEP=0 gbos_touchpad_reassert
check "TOUCHPAD_DEFAULTS=0 skips reassert" '[ ! -e "$KMSG" ]'

reset; PROP_DESKS=3; DESK_LIST="1001"
GBOS_DESK_SLEEP=0 gbos_default_desks
check "DEFAULT_DESKS=3 creates 2 empty desks" '[ "$DESK_LIST" = "1001,1002,1003" ] && grep -q "^gbos-desks: wanted=3 now=3 created=2$" "$KMSG"'
reset; PROP_DESKS=
GBOS_DESK_SLEEP=0 gbos_default_desks
check "DEFAULT_DESKS unset creates no extra desks" '[ ! -e "$KMSG" ]'

rm -f "$T/props"; PROP_ANIM=1500; gbos_desk_anim
check "DESK_ANIM_STIFFNESS=1500 sets lateral and fade_in stiffness to 1500000" 'grep -qx "persist.wm.debug.desktop_transitions.desk_switch.lateral_stiffness=1500000" "$T/props" && grep -qx "persist.wm.debug.desktop_transitions.desk_switch.fade_in_stiffness=1500000" "$T/props"'

check "hook.sh writes Point_{X,Y}_Out_Scale and Scroll_{X,Y}_Out_Scale into touchpad IDC" 'grep -q "gestureProp.Point_X_Out_Scale" "$U/hook.sh" && grep -q "gestureProp.Scroll_X_Out_Scale" "$U/hook.sh"'
check "patch_inputflinger_scroll binary is present and executable" '[ -x "$U/installer/bin/patch_inputflinger_scroll" ]'

[ "$fails" = 0 ] && echo TOUCHPAD_DEFAULTS_TEST_PASS || { echo "$fails check(s) failed"; exit 1; }
