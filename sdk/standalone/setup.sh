#!/bin/bash
# setup.sh - Your port's setup, for MiSTer's Scripts menu (copy it to /media/fat/Scripts/, named
# after your port, and set the four lines below). Part of the Pinedra SDK (docs/08-shipping.md,
# "Standalone"): the player runs it once after installing your port, and again with --off (or
# after deleting your folder) to undo it.
#
# It starts your daemon at every boot (a line in /media/fat/linux/user-startup.sh), starts it
# now, and puts your shortcut(s) into MiSTer's menu: each loads your copy of the Pinedra core
# under your core name (MiSTer's <setname>), which the daemon starts your program for. The daemon
# is the SDK's launcher (launcher.sh with your launcher.txt) unless DAEMON names your own, or
# none (DAEMON=""): docs/08-shipping.md, "Starting your program".
PORT_DIR=/media/fat/myport              # your port's folder (no spaces): your core, your daemon
CORE=myport/core/MyPort                 # your copy of the SDK's core, from /media/fat, without .rbf
MENU_DIR="/media/fat/_Other"            # a folder of MiSTer's menu (it starts with _)
SHORTCUTS=("My Port|My Port")           # "the shortcut's file name|the core name (setname)", one a game
DAEMON="$PORT_DIR/launcher.sh"          # what starts at boot: it must return at once (run itself in the background)
DAEMON_STOP="$PORT_DIR/launcher.sh --stop"   # how --off stops it

STARTUP=${STARTUP:-/media/fat/linux/user-startup.sh}
# the boot line and its comment carry this, so that --off finds them
TAG="[pinedra-port $PORT_DIR]"
EXE=${DAEMON%% *}                       # the daemon's file (its arguments after a space)

has_line() { grep -qF "$TAG" "$STARTUP" 2> /dev/null; }
remove_line() {
    has_line || return 0
    grep -vF -e "$TAG" "$STARTUP" > "$STARTUP.new" && mv "$STARTUP.new" "$STARTUP"
}

if [ "${1:-}" = --off ]; then
    [ -n "$DAEMON_STOP" ] && [ -x "${DAEMON_STOP%% *}" ] && $DAEMON_STOP > /dev/null
    remove_line
    for s in "${SHORTCUTS[@]}"; do rm -f "$MENU_DIR/${s%%|*}.mgl"; done
    rmdir "$MENU_DIR" 2> /dev/null
    echo "Done: the launcher no longer starts at boot, the shortcuts are out of the menu."
    exit 0
fi

[ -f "/media/fat/$CORE.rbf" ] || { echo "No core /media/fat/$CORE.rbf"; exit 1; }
if [ -n "$DAEMON" ]; then
    [ -f "$EXE" ] || { echo "No daemon $EXE"; exit 1; }
    chmod +x "$EXE"                     # files from update_all can come without the executable bit
fi
# the SDK's launcher: the programs its launcher.txt names executable too
if [ "$EXE" = "$PORT_DIR/launcher.sh" ] && [ -f "$PORT_DIR/launcher.txt" ]; then
    while IFS='|' read -r n p; do
        p=${p%$'\r'}
        case "$n" in '' | '#'*) continue ;; esac
        case "$p" in /*) ;; *) p=$PORT_DIR/$p ;; esac
        [ -f "$p" ] && chmod +x "$p"
    done < "$PORT_DIR/launcher.txt"
fi

if [ -n "$DAEMON" ] && ! has_line; then
    mkdir -p "$(dirname "$STARTUP")"
    [ -f "$STARTUP" ] || printf '#!/bin/sh\n' > "$STARTUP"
    [ -n "$(tail -c 1 "$STARTUP")" ] && echo >> "$STARTUP"
    printf '%s\n%s\n' "# $TAG: starts its programs on the Pinedra core (its setup script added this)" \
        "[ -x \"$EXE\" ] && $DAEMON # $TAG" >> "$STARTUP"
fi
mkdir -p "$MENU_DIR"
for s in "${SHORTCUTS[@]}"; do
    printf '<mistergamedescription>\n  <rbf>%s</rbf>\n  <setname same_dir="1">%s</setname>\n</mistergamedescription>\n' \
        "$CORE" "${s#*|}" > "$MENU_DIR/${s%%|*}.mgl"
done
[ -n "$DAEMON" ] && $DAEMON
echo "Done: pick ${SHORTCUTS[0]%%|*} in MiSTer's menu ($(basename "$MENU_DIR" | sed 's/^_//'))."
