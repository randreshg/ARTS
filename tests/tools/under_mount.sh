#!/bin/sh
# under_mount.sh <mount arguments> <command> [args...]: run the command with a
# tmpfs mounted by "mount -t tmpfs <mount arguments>".  In a mount namespace of
# its own (unshare -rm), which ends with it.
set -e
# shellcheck disable=SC2086
mount -t tmpfs $1
shift
exec "$@"
