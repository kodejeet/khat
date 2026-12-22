#!/bin/sh
# Run the staged Linux binaries in an empty profile on a private session bus.
# Usage: dbus-run-session -- timeout 30s sh tests/smoke-installed.sh "$PWD/stage"
set -eu

prefix=$(cd "$1" && pwd)
binary="$prefix/bin/khat"
helper="$prefix/bin/khat-settings"
test -x "$binary" && test -x "$helper"
grep -Fx "Exec=$binary --settings" "$prefix/share/applications/khat.desktop"
grep -Fx "ExecStart=$binary --background --foreground" "$prefix/share/systemd/user/khat.service"

unset DISPLAY WAYLAND_DISPLAY
profile=$(mktemp -d)
daemon=
cleanup() {
    if [ -n "$daemon" ]; then
        kill -TERM "$daemon" 2>/dev/null || true
        wait "$daemon" || true
    fi
    rm -rf -- "$profile"
}
trap cleanup EXIT
export HOME="$profile" XDG_CONFIG_HOME="$profile/config" XDG_DATA_HOME="$profile/data"
export XDG_CACHE_HOME="$profile/cache" XDG_RUNTIME_DIR="$profile/run"
export QT_QPA_PLATFORM=offscreen DBUS_SYSTEM_BUS_ADDRESS="unix:path=$profile/no-system-bus"
mkdir -m 700 "$XDG_RUNTIME_DIR"
socket="$XDG_RUNTIME_DIR/khat/instance.sock"
"$binary" --close-settings
test ! -S "$socket"
if ldd "$helper" | grep -E 'libQt6(Network|Sql)|not found'; then exit 1; fi
"$binary" --background --foreground &
daemon=$!
for i in $(seq 1 100); do
    kill -0 "$daemon"
    if [ -S "$socket" ]; then break; fi
    sleep 0.05
done
test -S "$socket"

settings_pids() {
    for child in $(cat "/proc/$daemon/task/$daemon/children"); do
        if [ "$(readlink "/proc/$child/exe")" = "$helper" ]; then echo "$child"; fi
    done
}

# Wait until the command handler responds. Never call --exit here since it
# can also stop unrelated khat processes owned by the same user.
"$binary" --background --foreground | grep -F "PID $daemon"
test -z "$(settings_pids)"
if grep -E 'libQt6(Gui|Widgets)' "/proc/$daemon/maps"; then exit 1; fi
grep -E '^(Rss|Pss|Private_Clean|Private_Dirty):' "/proc/$daemon/smaps_rollup"
"$binary" --settings
sleep 0.5
children=$(settings_pids)
test "$(echo "$children" | wc -w)" -eq 1
grep -q libQt6Widgets "/proc/$children/maps"
"$binary" --settings
sleep 0.2
test "$(settings_pids)" = "$children"

wait_for_close() {
    for i in $(seq 1 100); do
        if [ -z "$(settings_pids)" ] && [ ! -d "/proc/$children" ]; then break; fi
        sleep 0.05
    done
    test ! -d "/proc/$children"
    test -z "$(settings_pids)"
    "$binary" --background --foreground | grep -F "PID $daemon"
}

"$binary" --close-settings
"$binary" --close-settings
wait_for_close
"$binary" --settings
sleep 0.5
children=$(settings_pids)
test "$(echo "$children" | wc -w)" -eq 1
# Losing only the helper must leave the original daemon responsive and idle.
kill -KILL "$children"
wait_for_close
"$binary" --settings
sleep 0.5
children=$(settings_pids)
test "$(echo "$children" | wc -w)" -eq 1
if grep -E 'libQt6(Gui|Widgets)' "/proc/$daemon/maps"; then exit 1; fi
kill -TERM "$daemon"
wait "$daemon"
daemon=
test ! -e "$socket"
test ! -d "/proc/$children"
