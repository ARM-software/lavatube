#!/bin/sh
# Check the batch replayer's device-loss exit status and preserve CTest skips.
replay=$1
shift
"$replay" --require-device-fault "$@"
status=$?
case "$status" in
	2) exit 0 ;;
	77) exit 77 ;;
	*) echo "Expected replay device loss (exit 2), got exit $status" >&2; exit 1 ;;
esac
