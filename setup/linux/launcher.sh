#!/bin/sh
# FFNY Online -- starts the game this setup installed.
#
# Written by the setup into the install folder; it fills in the three paths below (shell-quoted) and
# rewrites the file on every install, update or repair. Steam's entry, the menu entry and the setup's
# PLAY button all start this file, so playing never needs the AppImage. It
#   - holds the play lock while the game runs, so no update or repair replaces a running game;
#   - gives the game its data folder and keeps the session's log;
#   - goes back to the version before, once, when the first start after an update crashes
#     (update-trial and rollback/, written by src/app_linux/setup.cpp);
#   - starts again when the game asks for it after an update (the file restart, src/hooks/updater.c).
SOURCE=@SOURCE@
DATA=@DATA@
EXECUTABLE=@EXECUTABLE@
ROOT=$(dirname "$(readlink -f "$0")")

fail() {
    echo "FFNY Online: $1" >&2
    if [ -n "$DISPLAY$WAYLAND_DISPLAY" ]; then
        if command -v kdialog > /dev/null 2>&1; then
            kdialog --title "FFNY Online" --sorry "$1"
        elif command -v zenity > /dev/null 2>&1; then
            zenity --warning --title="FFNY Online" --text="$1"
        fi
    fi
    exit 1
}

# The version before the update takes its place again: its receipt, this script and its setup.
go_back() {
    [ -f "$ROOT/rollback/installed.json" ] && [ -f "$ROOT/rollback/FFNY-Online" ] || return 1
    for name in installed.json FFNY-Online-Setup.AppImage FFNY-Online; do
        [ ! -f "$ROOT/rollback/$name" ] || mv -f "$ROOT/rollback/$name" "$ROOT/$name" || return 1
    done
    rm -rf "$ROOT/rollback" "$ROOT/update-trial"
}

[ -x "$EXECUTABLE" ] || fail "The game is not complete. Open the FFNY Online setup and choose Repair."

exec 9>> "$ROOT/play.lock" || fail "The install folder is not writable."
flock -n 9 || fail "The game or an update is already running."

[ ! -e "$ROOT/.setup-transaction" ] || fail "An update was interrupted. Open the FFNY Online setup and choose Repair."

cd "$SOURCE" || fail "The game folder is missing. Open the FFNY Online setup and choose Repair."
export DEFJAM_DATA="$DATA"
export DEFJAM_INSTALL_DIR="$ROOT"
export DEFJAM_SETUP_PATH="$ROOT/FFNY-Online-Setup.AppImage"    # the launcher's Open Setup
rm -f "$ROOT/restart"
# Which version is on trial, if one is: an update made meanwhile starts a trial of its own.
TRIAL=$(cat "$ROOT/update-trial" 2> /dev/null)

# Keep the ten newest session logs so a problem report always has the last run.
LOGS="${XDG_STATE_HOME:-$HOME/.local/state}/FFNY-Online/logs"
export DEFJAM_LOG_DIR="$LOGS"
LOG=/dev/null
if mkdir -p "$LOGS" 2> /dev/null; then
    ls -1 "$LOGS" 2> /dev/null | grep '^play-.*\.log$' | sort | head -n -9 | while read -r old; do
        rm -f "$LOGS/$old" "$LOGS/$old.err" "$LOGS/$old.err.seen" "$LOGS/$old.err.hang"
    done
    LOG="$LOGS/play-$(date +%Y%m%d-%H%M%S).log"
fi
ERRORS="$LOG"
[ "$LOG" = /dev/null ] || ERRORS="$LOG.err"

STARTED=$(date +%s)
"$EXECUTABLE" "$@" > "$LOG" 2> "$ERRORS" 9>&- &
GAME=$!
trap 'kill -TERM "$GAME" 2> /dev/null' TERM INT HUP
wait "$GAME"
CODE=$?
while kill -0 "$GAME" 2> /dev/null; do      # a signal ended the wait, not the game
    wait "$GAME"
    CODE=$?
done
trap - TERM INT HUP

if [ -n "$TRIAL" ] && [ "$TRIAL" = "$(cat "$ROOT/update-trial" 2> /dev/null)" ]; then
    case $CODE in
        129|130|137|143) ;;                 # ended from outside: says nothing about the version
        *)
            if [ "$CODE" -eq 0 ] || [ $(($(date +%s) - STARTED)) -ge 30 ]; then
                rm -rf "$ROOT/rollback" "$ROOT/update-trial"
            elif go_back; then
                echo "FFNY Online: the new version ended with $CODE at its first start; back to the one before." | tee -a "$ERRORS" >&2
                exec 9>&-
                exec "$ROOT/FFNY-Online" "$@"
            fi ;;
    esac
fi

if [ -e "$ROOT/restart" ]; then
    rm -f "$ROOT/restart"
    exec 9>&-
    exec "$ROOT/FFNY-Online" "$@"
fi
exit "$CODE"
