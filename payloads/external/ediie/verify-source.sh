#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
set -eu

source=$1
if [ ! -e "$source/.git" ]; then
	echo 'Prepare edIIe: sh payloads/external/ediie/prepare-source.sh' >&2
	exit 1
fi
payload_git()
(
	# An alternate producer index does not describe the payload checkout.
	unset GIT_INDEX_FILE
	git -C "$source" "$@"
)

actual=$(payload_git rev-parse HEAD)
if [ "${2:-}" = --release ]; then
	test "$#" -eq 2 || exit 1
	revision=$(cat "$(dirname "$0")/release-revision")
	set -- "$source" --revision "$revision"
fi
if [ "${2:-}" = --revision ]; then
	if [ "$#" -ne 3 ] || [ "$actual" != "$3" ]; then
		echo 'Prepared edIIe revision does not match the board release pin' >&2
		exit 1
	fi
	set -- "$source"
fi
case "${2:-}" in
	--record-local) expected=$actual ;;
	'') expected=$(payload_git rev-parse --verify -q refs/worktree/ediie/prepared ||
		       payload_git rev-parse --verify -q refs/ediie/prepared) || {
		echo 'Prepare edIIe: sh payloads/external/ediie/prepare-source.sh' >&2
		exit 1
	} ;;
	*) exit 1 ;;
esac
status=$(payload_git status --porcelain --untracked-files=normal --ignore-submodules=none)
if [ "$actual" != "$expected" ] || [ -n "$status" ]; then
	echo 'edIIe must match the clean revision selected during source preparation' >&2
	exit 1
fi
submodules=$(payload_git submodule status --recursive)
if printf '%s\n' "$submodules" | grep -Eq '^[+U-]'; then
	echo 'Re-run edIIe source preparation to initialize dependencies' >&2
	exit 1
fi
if [ "${2:-}" = --record-local ]; then
	payload_git update-ref refs/worktree/ediie/prepared "$actual"
	printf 'Prepared local edIIe revision %s\n' "$actual"
fi
