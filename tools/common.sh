# SPDX-License-Identifier: GPL-2.0-or-later
# What the other scripts share. They set $root and read this file.
devkitpro=${DEVKITPRO:-/opt/devkitpro}
gcc=$devkitpro/devkitA64/bin/aarch64-none-elf-
# The compilers and generators for Mesa are in a container, which build.sh makes.
image=${OUNCARIUM_IMAGE:-ouncevk:latest}
stamps=$root/build/stamps
logs=$root/build/logs
mkdir -p "$stamps" "$logs"

fail() {
	echo "$*" >&2
	exit 1
}

# changed NAME FILE...: whether something was made from other files than these. After it is
# made, done_with NAME remembers them.
changed() {
	stamp=$1
	shift
	now=$(cat "$@" | shasum -a 256 | cut -c1-64)
	[ "$(cat "$stamps/$stamp" 2>/dev/null)" != "$now" ]
}
done_with() {
	echo "$now" > "$stamps/$1"
}

# logged NAME COMMAND...: runs a command with its output in a file, and shows the end of it
# when the command fails.
logged() {
	log=$logs/$1.txt
	shift
	"$@" > "$log" 2>&1 < /dev/null || {
		tail -40 "$log" >&2
		fail "That failed. All of it is in $log"
	}
}
