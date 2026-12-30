#!/system/bin/sh
# Launches the passive 4-finger horizontal touchpad desk-swipe daemon when DESK_SWIPE is enabled in gbos.cfg.
MODE=$(getprop ro.gbos.desk_swipe)
case "$MODE" in
  1|natural) ARGS="--invert --thresh-mm 6" ;;
  traditional) ARGS="--thresh-mm 6" ;;
  *) exit 0 ;;
esac
BIN=/postinstall/gbos/installer/bin/desk_swipe_daemon
[ -f "$BIN" ] || exit 0
cp "$BIN" /data/local/tmp/desk_swipe_daemon || exit 1
chmod 0755 /data/local/tmp/desk_swipe_daemon
exec /data/local/tmp/desk_swipe_daemon $ARGS
