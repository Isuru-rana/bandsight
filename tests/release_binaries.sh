#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# What the binaries must carry, and must not. Packages up to 0.7.1 shipped a
# root daemon with no stack protector or fortified calls and a megabyte of BPF
# debug information, and nothing said so.
#
# usage: release_binaries.sh <build dir> <build type>
set -u
build=$1
type=$2
failed=0

fail() { echo "FAIL: $*" >&2; failed=1; }

for bin in bandsightd bandsight-cli bandsight; do
    f=$build/$bin
    [ -e "$f" ] || continue   # the GUI is optional
    readelf -hW "$f" | grep -q 'Type:.*DYN' || fail "$bin is not position independent"
    readelf -dW "$f" | grep -qE 'BIND_NOW|Flags:.*NOW' || fail "$bin has no full RELRO (BIND_NOW)"
    readelf --dyn-syms -W "$f" | grep -q '__stack_chk_fail' || fail "$bin has no stack protector"
    # Fortified calls need an optimised build.
    case $type in
        Release|RelWithDebInfo|MinSizeRel)
            readelf --dyn-syms -W "$f" | grep -qE '_chk(@|$)' || fail "$bin has no fortified calls" ;;
    esac
done

readelf -SW "$build/bandsight.bpf.o" | grep -q '\.debug_info' && fail "the embedded BPF object carries debug information"
readelf -SW "$build/bandsight.bpf.o" | grep -q '\.BTF' || fail "the embedded BPF object lost its BTF"

if [ -e "$build/bandsight" ]; then
    readelf -dW "$build/bandsight" | grep -E 'NEEDED.*Qt6(Sql|Charts)' && fail "the GUI links a Qt module it does not use"
fi

[ "$failed" = 0 ] && echo "release_binaries: all checks passed"
exit "$failed"
