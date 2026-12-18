#!/bin/bash
# Keep MariaDB accepting writes until the game releases its inherited lock.
# Both services mount the same local volume, even on a Docker-wide SIGTERM.
set -u
stopping=0
stop_database() {
    (( stopping == 0 )) || return
    stopping=1
    trap '' TERM INT
    until flock -x -w 10 9; do
        kill -0 "$child" 2>/dev/null || return
        echo '[ShutdownOrder] waiting for game release, final save unconfirmed' >&2
        sleep 1
    done
    echo '[ShutdownOrder] game released, stopping MariaDB'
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
