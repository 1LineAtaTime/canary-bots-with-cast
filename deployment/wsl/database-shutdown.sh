#!/bin/bash
# Keep MariaDB accepting writes until the game releases its inherited lock.
# Both services mount the same local volume, even on a Docker-wide SIGTERM.
set -u
stopping=0
stop_database() {
    (( stopping == 0 )) || return
    stopping=1
    trap '' TERM INT
    if flock -x -w 125 9; then
        echo '[ShutdownOrder] game released, stopping MariaDB'
    else
        echo '[ShutdownOrder] ERROR game still running or lock unavailable, final save unconfirmed' >&2
    fi
    kill -TERM "$child" 2>/dev/null || :
}

exec 9</run/canary-shutdown || exit 1
command -v flock >/dev/null || exit 1
docker-entrypoint.sh "$@" 9<&- &
child=$!
trap stop_database TERM INT
wait "$child"
result=$?
# A trapped signal interrupts wait. Reap the actual child before leaving PID 1.
if (( stopping )); then
    wait "$child"
    result=$?
fi
exit "$result"
