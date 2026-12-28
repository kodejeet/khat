#!/bin/sh
# Run the staged Linux binaries in an empty profile on a private session bus.
# Usage: dbus-run-session -- timeout 45s sh tests/smoke-installed.sh "$PWD/stage" [cli|gui|both]
set -eu

prefix=$(cd "$1" && pwd)
mode="${2:-both}"
daemon_bin="$prefix/libexec/khat/khatd"
cli_bin="$prefix/bin/khat"
gui_bin="$prefix/bin/khat-settings"
desktop="$prefix/share/applications/khat.desktop"
priority_desktop="$prefix/share/applications/khat-priority.desktop"
service="$prefix/share/systemd/user/khat.service"

case "$mode" in
    cli|gui|both) ;;
    *) echo "Usage: $0 <prefix> [cli|gui|both]" >&2; exit 2 ;;
esac

test -x "$daemon_bin"
grep -Eq "^ExecStart=\"?.*khatd\"? --foreground$" "$service"
grep -Fq "$daemon_bin" "$service" || grep -Fq "$(printf '%s' "$daemon_bin" | sed 's/%/%%/g; s/\$/$$/g')" "$service"
if ldd "$daemon_bin" | grep -E 'libQt6(Gui|Widgets)|not found'; then exit 1; fi
test -f "$prefix/share/icons/hicolor/48x48/apps/khat.png"
test -f "$desktop"
test -f "$priority_desktop"
grep -Fx "NoDisplay=true" "$priority_desktop"

if [ "$mode" = cli ] || [ "$mode" = both ]; then
    test -x "$cli_bin"
    test -f "$prefix/share/man/man1/khat.1"
    if ldd "$cli_bin" | grep -E 'libQt6(Gui|Widgets|Sql|DBus)|not found'; then exit 1; fi
else
    test ! -e "$cli_bin"
    test ! -e "$prefix/share/man/man1/khat.1"
fi

if [ "$mode" = gui ] || [ "$mode" = both ]; then
    test -x "$gui_bin"
    grep -Eq "^Exec=\"?.*khat-settings\"?$" "$desktop"
    grep -Fx "TryExec=$gui_bin" "$desktop"
    if ldd "$gui_bin" | grep -E 'libQt6Sql|not found'; then exit 1; fi
else
    test ! -e "$gui_bin"
    grep -Fx "NoDisplay=true" "$desktop"
    grep -Eq "^Exec=\"?.*khat\"? --check-now$" "$desktop"
    grep -Fx "TryExec=$cli_bin" "$desktop"
fi

unset DISPLAY WAYLAND_DISPLAY
profile=$(mktemp -d)
daemon=
cleanup() {
    if [ -n "$daemon" ] && [ -e "/proc/$daemon/exe" ] && [ "/proc/$daemon/exe" -ef "$daemon_bin" ]; then
        kill -TERM "$daemon" 2>/dev/null || true
        wait "$daemon" || true
    fi
    rm -rf -- "$profile"
}
trap cleanup EXIT
export HOME="$profile" XDG_CONFIG_HOME="$profile/config" XDG_DATA_HOME="$profile/data"
export XDG_CACHE_HOME="$profile/cache" XDG_RUNTIME_DIR="$profile/run" XDG_STATE_HOME="$profile/state"
export QT_QPA_PLATFORM=offscreen DBUS_SYSTEM_BUS_ADDRESS="unix:path=$profile/no-system-bus"
mkdir -m 700 "$XDG_RUNTIME_DIR"
socket="$XDG_RUNTIME_DIR/khat/instance.sock"

if [ "$mode" = cli ]; then
    "$cli_bin" --close-settings
    test ! -S "$socket"
    "$cli_bin" | grep -F "Daemon: stopped"
    test ! -S "$socket"
    set +e
    "$cli_bin" --settings >/dev/null 2>&1
    rc=$?
    set -e
    test "$rc" -eq 8
    test ! -S "$socket"
fi

"$daemon_bin" --foreground &
daemon=$!
for i in $(seq 1 100); do
    kill -0 "$daemon"
    if [ -S "$socket" ]; then break; fi
    sleep 0.05
done
test -S "$socket"
if grep -E 'libQt6(Gui|Widgets)' "/proc/$daemon/maps"; then exit 1; fi
grep -E '^(Rss|Pss|Private_Clean|Private_Dirty):' "/proc/$daemon/smaps_rollup"

settings_pids() {
    for child in $(cat "/proc/$daemon/task/$daemon/children"); do
        if [ -e "/proc/$child/exe" ] && [ "$(readlink "/proc/$child/exe")" = "$gui_bin" ]; then
            echo "$child"
        fi
    done
}

check_processes() {
    check_mail=
    check_ui=
    for proc in /proc/[0-9]*; do
        if [ ! -e "$proc/exe" ]; then continue; fi
        if [ "$proc/exe" -ef "$daemon_bin" ]; then
            test "$(cat "$proc/comm")" = khatd
            check_mail="$check_mail $proc"
        elif [ "$mode" != cli ] && [ "$proc/exe" -ef "$gui_bin" ]; then
            test "$(cat "$proc/comm")" = khat-settings
            check_ui="$check_ui $proc"
        fi
    done
    test "$check_mail" = " /proc/$daemon"
    if [ -n "$1" ]; then
        test "$check_ui" = " /proc/$1"
    else
        test -z "$check_ui"
    fi
    echo "Daemon $check_mail  Settings $check_ui"
}

check_processes ""
"$daemon_bin" --foreground | grep -F "PID $daemon"

# Exercise reset with a running daemon and no dependency on the CLI.
helper="$(dirname "$0")/../test-local"
if command -v python3 >/dev/null && [ -x "$helper" ]; then
    db="$XDG_DATA_HOME/khat/state.db"
    test -s "$db"
    "$helper" reset
    wait "$daemon"
    daemon=
    test ! -e "$db"
    test ! -S "$socket"
    "$helper" restore
    test -s "$db"
    "$daemon_bin" --foreground &
    daemon=$!
    for i in $(seq 1 100); do
        if [ -S "$socket" ]; then break; fi
        sleep 0.05
    done
    "$daemon_bin" --foreground | grep -F "PID $daemon"
fi

if [ "$mode" = cli ]; then
    "$cli_bin" | grep -F "Daemon: running"
    set +e
    check_out=$("$cli_bin" --check-now 2>&1)
    check_rc=$?
    set -e
    echo "$check_out" | grep -F "No authorized accounts"
    test "$check_rc" -ne 0
    "$cli_bin" --exit
    wait "$daemon" || true
    daemon=
    test ! -S "$socket"
    exit 0
fi

if [ "$mode" = both ]; then
    "$cli_bin" --close-settings
    "$cli_bin" --settings
else
    "$gui_bin" --socket "$socket" &
fi

for i in $(seq 1 100); do
    children=$(settings_pids)
    if [ -n "$children" ]; then break; fi
    # In gui-only mode, khat-settings is launched directly (not child of khatd).
    if [ "$mode" = gui ]; then
        for proc in /proc/[0-9]*; do
            if [ -e "$proc/exe" ] && [ "$proc/exe" -ef "$gui_bin" ]; then
                children=$(basename "$proc")
                break
            fi
        done
        if [ -n "$children" ]; then break; fi
    fi
    sleep 0.05
done
test "$(echo "$children" | wc -w)" -eq 1
grep -q libQt6Widgets "/proc/$children/maps"
check_processes "$children"

if [ "$mode" = both ]; then
    "$cli_bin" --settings
    sleep 0.2
    test "$(settings_pids)" = "$children"
    "$cli_bin" --close-settings
    for i in $(seq 1 100); do
        if [ ! -d "/proc/$children" ]; then break; fi
        sleep 0.05
    done
    test ! -d "/proc/$children"
    check_processes ""
    "$cli_bin" --settings
    for i in $(seq 1 100); do
        children=$(settings_pids)
        if [ -n "$children" ]; then break; fi
        sleep 0.05
    done
    test "$(echo "$children" | wc -w)" -eq 1
    kill -KILL "$children"
    for i in $(seq 1 100); do
        if [ ! -d "/proc/$children" ]; then break; fi
        sleep 0.05
    done
    check_processes ""
    "$daemon_bin" --foreground | grep -F "PID $daemon"
else
    # Duplicate GUI launch exits cleanly without opening a second window.
    timeout 5s "$gui_bin" --socket "$socket"
    sleep 0.2
    check_processes "$children"
    kill -KILL "$children"
    for i in $(seq 1 100); do
        if [ ! -d "/proc/$children" ]; then break; fi
        sleep 0.05
    done
    check_processes ""
fi

kill -TERM "$daemon"
wait "$daemon"
daemon=
test ! -S "$socket"

# Cold start: frontend starts khatd automatically when stopped.
if [ "$mode" = both ]; then
    timeout 8s "$cli_bin" --settings
else
    "$gui_bin" &
fi
for i in $(seq 1 100); do
    if [ -f "$XDG_RUNTIME_DIR/khat/instance.lock" ] && [ -S "$socket" ]; then break; fi
    sleep 0.05
done
daemon=$(head -n 1 "$XDG_RUNTIME_DIR/khat/instance.lock")
test "$daemon" -gt 1
test "/proc/$daemon/exe" -ef "$daemon_bin"
kill -TERM "$daemon"
for i in $(seq 1 100); do
    if [ ! -S "$socket" ]; then break; fi
    sleep 0.05
done
test ! -S "$socket"
daemon=
