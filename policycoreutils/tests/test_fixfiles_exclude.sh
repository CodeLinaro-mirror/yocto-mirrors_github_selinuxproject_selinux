#!/bin/bash
#
# Check that fixfiles passes the directories in fixfiles_exclude_dirs to
# setfiles and restorecon literally, whatever characters they contain, and
# in the form that these compare with the paths they walk.
#
# Run a copy of fixfiles that reads a scratch configuration, finds scratch
# mount points and runs stand-ins that record their arguments.
#
set -u

FIXFILES=${FIXFILES:-./scripts/fixfiles}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/fixfiles-exclude.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT

fail() {
	echo "FAIL: $*" >&2
	exit 1
}

mkdir -p "$tmp/conf/targeted/contexts/files" "$tmp/bin" "$tmp/run" "$tmp/fs" \
	"$tmp/fs/private[1]" "$tmp/fs/private1" "$tmp/fs/with space" \
	"$tmp/fs/my-e dir" "$tmp/fs/dots/sub" "$tmp/fs/slashes" \
	"$tmp/fs/peer " "$tmp/fs/peer"
echo '/.* system_u:object_r:default_t:s0' > \
	"$tmp/conf/targeted/contexts/files/file_contexts"
echo '/old system_u:object_r:default_t:s0' > "$tmp/previous"

# Record each argument in brackets, so that split names show.
for name in setfiles restorecon; do
	cat > "$tmp/bin/$name" <<-EOF
	#!/bin/bash
	printf '[%s]' "\$@" >> "$tmp/args"
	echo >> "$tmp/args"
	EOF
done
printf '#!/bin/bash\necho "0 /some/file"\n' > "$tmp/bin/rpm"
chmod +x "$tmp/bin/"*
export PATH="$tmp/bin:$PATH"

sed -e "s|^SELINUX_CONFDIRS=.*|SELINUX_CONFDIRS='$tmp/conf'|" \
	-e "s|^SETFILES=.*|SETFILES='$tmp/bin/setfiles'|" \
	-e "s|^RESTORECON=.*|RESTORECON='$tmp/bin/restorecon'|" \
	-e 's|^FILESYSTEMSRW=.*|FILESYSTEMSRW=$MOUNTS|' \
	-e 's|^FILESYSTEMSRO=.*|FILESYSTEMSRO=|' \
	-e 's|/usr/sbin/genhomedircon|/nonexistent|g' \
	-e "s|mktemp -p /run|mktemp -p '$tmp/run'|" \
	"$FIXFILES" > "$tmp/fixfiles"
[ "$(grep -c -F "$tmp" "$tmp/fixfiles")" = 4 ] &&
	grep -q -F 'FILESYSTEMSRW=$MOUNTS' "$tmp/fixfiles" &&
	! grep -q genhomedircon "$tmp/fixfiles" ||
	fail "cannot redirect $FIXFILES"

# run OPTION... - run fixfiles with stdout in $out and the recorded
# arguments in $args
run() {
	rm -f "$tmp/args"
	out=$(bash "$tmp/fixfiles" "$@" < /dev/null 2>&1) ||
		fail "fixfiles $*: $out"
	args=$(cat "$tmp/args" 2>/dev/null) || fail "fixfiles $* ran nothing"
}

cat > "$tmp/conf/fixfiles_exclude_dirs" <<EOF
# a comment
relative
$tmp/fs/missing
$tmp/fs/private[1]
$tmp/fs/with space
$tmp/fs/my-e dir/
$tmp/.//fs/././dots//sub/.
$tmp///fs/slashes///
EOF
# The blank at the end is part of the name: there is a sibling without it.
echo "$tmp/fs/peer " >> "$tmp/conf/fixfiles_exclude_dirs"
excludes="[-e][$tmp/fs/private[1]][-e][$tmp/fs/with space]"
excludes+="[-e][$tmp/fs/my-e dir][-e][$tmp/fs/dots/sub][-e][$tmp/fs/slashes]"
excludes+="[-e][$tmp/fs/peer ]"
export MOUNTS="$tmp/fs"

count=0
check() {
	run "$@"
	[[ $args == *"$excludes"* ]] ||
		fail "fixfiles $*: expected $excludes, got $args"
	[[ $args != *private1* ]] || fail "fixfiles $*: excluded private1: $args"
	[[ $args != *"[$tmp/fs/peer]"* ]] ||
		fail "fixfiles $*: excluded the sibling without a blank: $args"
	count=$((count + 1))
}

check check
check check "$tmp/fs"
check -R some-package check
check -N 2000-01-01 check
if [ -x /usr/bin/diff ]; then
	check -C "$tmp/previous" check
fi

run check
for name in "private[1]" "with space" "my-e dir" dots/sub slashes "peer "; do
	grep -q -x -F "skipping the directory $tmp/fs/$name" <<< "$out" ||
		fail "$name is not reported: $out"
done

# With -M setfiles walks a bind mount of the file system below a temporary
# directory.  The stand-in for mount copies the directories there.
printf '#!/bin/bash\n[ "$1" = -m ] && shift && exec "$@"\n' > "$tmp/bin/unshare"
printf '#!/bin/bash\ncp -r "$2/." "$3"\n' > "$tmp/bin/mount"
printf '#!/bin/bash\n' > "$tmp/bin/umount"
chmod +x "$tmp/bin/"*
# An excluded directory on another file system is not there.
mkdir "$tmp/other"
echo "$tmp/other" >> "$tmp/conf/fixfiles_exclude_dirs"
run -M check
args=$(sed "s|$tmp/run/fixfiles\.[^]/]*||g" <<< "$args")
[[ $args == "[-v]$excludes[-n][-q]["*"/file_contexts][-r][][$tmp/fs]" ]] ||
	fail "fixfiles -M check: expected $excludes, got $args"
count=$((count + 1))

# Only the mounts that are excluded, or below an excluded directory, go.
MOUNTS="$tmp/fs/private1 $tmp/fs/slashes $tmp/fs/dots $tmp/fs/dots/sub/mount"
run check
[[ $args == *"file_contexts][$tmp/fs/private1][$tmp/fs/dots]" ]] ||
	fail "wrong mounts are relabeled: $args"

# An excluded / is only the root mount, however it is spelled.
for name in / // /. /./; do
	echo "$name" > "$tmp/conf/fixfiles_exclude_dirs"
	MOUNTS="/ $tmp/fs"
	run check
	[[ $args == *"[-e][/]"*"file_contexts][$tmp/fs]" ]] ||
		fail "wrong mounts are relabeled with $name excluded: $args"
	run -M check
	[[ $args != *"[-e]"* ]] ||
		fail "-M with $name excluded skips a file system: $args"
done

echo "PASS: fixfiles excludes directories literally in $count modes"
