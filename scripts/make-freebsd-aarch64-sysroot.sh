#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Creates the FreeBSD aarch64 sysroot that cmake/toolchains/aarch64-freebsd-clang.cmake builds against: the
# headers and libraries of the official FreeBSD release's base.txz for arm64/aarch64, pinned by its release and
# its SHA-256.
#
# Usage: scripts/make-freebsd-aarch64-sysroot.sh [--refresh | --check | --release] [<sysroot>]
#
#   <sysroot>   where to create it; default $ISOLINE_FREEBSD_AARCH64_SYSROOT, else
#               ~/.cache/isoline/sysroot-freebsd-aarch64-<release> (the toolchain file's default)
#   --refresh   recreate it even when it is already there
#   --check     create nothing: exit 0 when it is complete and made from the pinned archive, else 1, naming
#               what it lacks
#   --release   print the pinned release (the FreeBSD VM the tests run in boots the same) and exit
#
# Idempotent: a complete sysroot made from the pinned archive is left alone; one made from another (its stamp
# file, .isoline-sysroot-archive, names the archive's SHA-256) is recreated. The path of the sysroot is the last
# line printed.
# Needs curl, xz-capable tar, and sha256sum or shasum. No root, no emulator: the archive is only unpacked.
#
# @see docs/cross-compiling.md

set -eu

# The pin: the release, and the SHA-256 of its arm64/aarch64 base.txz as its MANIFEST lists it. The release is
# the one .github/actions/freebsd boots, so that the libraries the tests link against are the VM's own. An
# end-of-life release moves to the archive; the mirrors are tried in order, and the SHA-256 is what is trusted.
release="14.3"
sha256="f83e824cb7a20dbadb2888a8bd253e6a1ac35024cc6dc8af9f3e229f75ec7129"
mirrors="https://download.freebsd.org/releases
https://archive.freebsd.org/old-releases
http://ftp-archive.freebsd.org/pub/FreeBSD-Archive/old-releases"
archivePath="arm64/aarch64/$release-RELEASE/base.txz"

refresh=no
sysroot="${ISOLINE_FREEBSD_AARCH64_SYSROOT:-$HOME/.cache/isoline/sysroot-freebsd-aarch64-$release}"
for arg in "$@"; do
    case "$arg" in
        --refresh) refresh=yes ;;
        --check) refresh=check ;;
        --release) echo "$release"; exit 0 ;;
        -h|--help) sed -n '4,21p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        -*) echo "make-freebsd-aarch64-sysroot: unknown option $arg" >&2; exit 2 ;;
        *) sysroot="$arg" ;;
    esac
done

# What the toolchain file and the C++ build need from it, one entry per line (a trailing / names a directory):
# the C library, libc++'s headers and library, the target's sys/ headers, and the crt files clang's driver links.
required="lib/libc.so.7
usr/lib/libc.so
usr/lib/libc++.so
usr/include/c++/v1/
usr/include/sys/types.h
usr/lib/crt1.o"

# The file that records which archive a sysroot was unpacked from.
stamp=".isoline-sysroot-archive"

# Whether $1 holds every required entry and was made from the pinned archive; names what is wrong on stderr.
isComplete() {
    complete=yes
    for entry in $required; do
        case "$entry" in
            */) [ -d "$1/$entry" ] ;;
            *) [ -e "$1/$entry" ] ;;
        esac || { echo "make-freebsd-aarch64-sysroot: $1 lacks $entry" >&2; complete=no; }
    done
    if [ ! -f "$1/$stamp" ]; then
        echo "make-freebsd-aarch64-sysroot: $1 lacks $stamp, the archive it was made from" >&2
        complete=no
    elif [ "$(cat "$1/$stamp")" != "$sha256" ]; then
        echo "make-freebsd-aarch64-sysroot: $1 was made from $(cat "$1/$stamp"), not the pinned $sha256" >&2
        complete=no
    fi
    [ "$complete" = yes ]
}

if [ "$refresh" = check ]; then
    isComplete "$sysroot"
    exit
fi

if [ "$refresh" = no ] && isComplete "$sysroot" 2>/dev/null; then
    echo "make-freebsd-aarch64-sysroot: up to date" >&2
    echo "$sysroot"
    exit 0
fi

command -v curl >/dev/null || { echo "make-freebsd-aarch64-sysroot: curl is not installed" >&2; exit 1; }
if command -v sha256sum >/dev/null; then
    digestOf() { sha256sum "$1" | cut -d ' ' -f 1; }
else
    digestOf() { shasum -a 256 "$1" | cut -d ' ' -f 1; }
fi

staging="$sysroot.new"
archive="$sysroot.base.txz"
cleanup() {
    rm -rf "$staging" "$archive"
}
# POSIX sh runs an EXIT trap on exit, not on a signal: INT and TERM exit, which then runs it.
trap cleanup EXIT
trap 'exit 130' INT TERM

mkdir -p "$(dirname "$sysroot")"
fetched=no
for mirror in $mirrors; do
    echo "make-freebsd-aarch64-sysroot: fetching $mirror/$archivePath" >&2
    if curl -fsSL --retry 3 --retry-delay 5 --connect-timeout 20 -o "$archive" "$mirror/$archivePath"; then
        digest=$(digestOf "$archive")
        if [ "$digest" = "$sha256" ]; then
            fetched=yes
            break
        fi
        echo "make-freebsd-aarch64-sysroot: $mirror served SHA-256 $digest, not the pinned $sha256" >&2
    fi
done
[ "$fetched" = yes ] || { echo "make-freebsd-aarch64-sysroot: no mirror served the pinned base.txz" >&2; exit 1; }

rm -rf "$staging"
mkdir -p "$staging"
# Of base.txz, the headers, and the libraries and crt files the linker reads (lib holds libc.so.7, libthr,
# libgcc_s and libcxxrt, which usr/lib's linker scripts and libc++ name).
tar -xJf "$archive" -C "$staging" ./usr/include ./usr/lib ./lib
echo "$sha256" > "$staging/$stamp"
isComplete "$staging" || { echo "make-freebsd-aarch64-sysroot: base.txz lacks the C/C++ development files" >&2; exit 1; }

rm -rf "$sysroot"
mv "$staging" "$sysroot"
echo "make-freebsd-aarch64-sysroot: created" >&2
echo "$sysroot"
