#!/bin/sh
#
# setfiles -r must accept every spelling of the alternate root: the pathnames
# to label are canonicalized with realpath(3) before they are matched against
# it, so a relative root, a root with redundant components or a root reached
# through a symbolic link has to be canonicalized in the same way.
#
# Runs with -n (no labels are changed), so neither root nor SELinux is needed.
# With SELinux enabled, setfiles reports nothing to relabel on a file system
# without labels, and checks the contexts against the policy of the host. The
# test is skipped where that keeps setfiles without -r from reporting them.
#
set -eu

# The libselinux that setfiles is tested with may be built with sanitizers,
# which the system utilities used below cannot load: keep it to setfiles.
SETFILES_LIBRARY_PATH=${LD_LIBRARY_PATH:-}
unset LD_LIBRARY_PATH

BASEDIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
SETFILES=${SETFILES:-"${BASEDIR}/../setfiles/setfiles"}
OUTDIR=$(mktemp -d "${TMPDIR:-/tmp}/setfiles-alt-root.XXXXXX")
trap 'rm -rf "$OUTDIR"' EXIT HUP INT TERM
# The expected output names the files by their canonical pathnames.
OUTDIR=$(CDPATH= cd -- "$OUTDIR" && pwd -P)

mkdir -p "$OUTDIR/real/rootfs/etc" "$OUTDIR/real/other"
ln -s real "$OUTDIR/link"
ln -s / "$OUTDIR/slash"
cat > "$OUTDIR/file_contexts" <<'EOF'
/		system_u:object_r:root_t:s0
/etc(/.*)?	system_u:object_r:etc_t:s0
EOF

count=0

run_setfiles() {
    LD_LIBRARY_PATH="$SETFILES_LIBRARY_PATH" "$SETFILES" -n -F -v -r "$1" \
        "$OUTDIR/file_contexts" "$2" > "$OUTDIR/output" 2>&1
}

fail() {
    cat "$OUTDIR/output"
    echo "FAIL: setfiles -r $1 file_contexts $2: $3" >&2
    exit 1
}

# labels_etc ALT_ROOTPATH PATHNAME: rootfs/etc has to be labeled as /etc
labels_etc() {
    run_setfiles "$1" "$2" || fail "$1" "$2" "failed"
    grep -q "^Would relabel $OUTDIR/real/rootfs/etc from .* to system_u:object_r:etc_t:s0\$" \
        "$OUTDIR/output" || fail "$1" "$2" "rootfs/etc is not labeled as /etc"
    count=$((count + 1))
}

# The same label without -r, to see whether the host lets setfiles report it.
printf '%s(/.*)?\tsystem_u:object_r:etc_t:s0\n' "$OUTDIR/real/rootfs" \
    > "$OUTDIR/file_contexts.probe"
LD_LIBRARY_PATH="$SETFILES_LIBRARY_PATH" "$SETFILES" -n -F -v \
    "$OUTDIR/file_contexts.probe" "$OUTDIR/real/rootfs" \
    > "$OUTDIR/output" 2>&1 || true
if ! grep -q "^Would relabel $OUTDIR/real/rootfs/etc from .* to system_u:object_r:etc_t:s0\$" \
    "$OUTDIR/output"; then
    cat "$OUTDIR/output"
    echo "SKIP: setfiles -n does not report the test label on this host"
    exit 0
fi

# Relative pathnames are relative to the parent directory of the root.
cd "$OUTDIR/real"

labels_etc "$OUTDIR/real/rootfs" "$OUTDIR/real/rootfs"
labels_etc rootfs rootfs
labels_etc ./rootfs/ rootfs
labels_etc ../real/rootfs "$OUTDIR/real/rootfs"
labels_etc "$OUTDIR/real//rootfs/." "$OUTDIR/real/rootfs"
labels_etc "$OUTDIR/link/rootfs" "$OUTDIR/link/rootfs"
labels_etc "$OUTDIR/link/rootfs" rootfs/etc

# A pathname outside of the alternate root still has to be rejected.
if run_setfiles rootfs other; then
    fail rootfs other "succeeded"
fi
grep -q "$OUTDIR/real/other is not located in alt_rootpath" "$OUTDIR/output" ||
    fail rootfs other "failed for another reason"
count=$((count + 1))

# "/" is not an alternate root, however it is spelled.
for root in / // /. /../ "$OUTDIR/slash"; do
    if run_setfiles "$root" rootfs; then
        fail "$root" rootfs "succeeded"
    fi
    grep -qF "invalid alt_rootpath: $root" "$OUTDIR/output" ||
        fail "$root" rootfs "failed for another reason"
    count=$((count + 1))
done

printf '%s\n' "setfiles alt root: $count cases passed"
