#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

set -eu

source=$1
revision=$2

fail()
{
	echo "EDK2 release source check: $*" >&2
	exit 1
}

cd "$source"
[ "$(git rev-parse --show-toplevel)" = "$(pwd -P)" ] ||
	fail "selected source is not the Git worktree root"
case "$revision" in
	*[!0-9a-fA-F]*) fail "release revision must be a commit ID" ;;
esac
[ "${#revision}" -eq 40 ] || fail "release revision must be a commit ID"
revision=$(printf '%s' "$revision" | tr 'A-F' 'a-f')
if ! git cat-file -e "${revision}^{commit}" 2>/dev/null; then
	git fetch --no-tags origin "$revision" ||
		git fetch --no-tags origin '+refs/heads/*:refs/remotes/origin/*' \
			'+refs/tags/*:refs/edk2/release-tags/*' ||
		fail "cannot fetch commit $revision"
fi
[ "$(git rev-parse --verify -q "${revision}^{commit}")" = "$revision" ] ||
	fail "$revision is not a commit"

dirty=$(git diff --name-only HEAD --)
[ -z "$dirty" ] || fail "tracked source is modified: $dirty"
git checkout --detach "$revision"
git submodule update --init --checkout --recursive

[ "$(git rev-parse HEAD)" = "$revision" ] ||
	fail "checked out revision does not match the requested commit"
git diff --quiet HEAD -- || fail "tracked source is modified"
git submodule status --recursive | grep -Eq '^[+-U]' &&
	fail "submodule revision does not match the checked out source"
git submodule foreach --recursive 'git diff --quiet HEAD -- || exit 1' >/dev/null ||
	fail "tracked submodule source is modified"
