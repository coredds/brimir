#!/bin/bash
# Checks a core built by a libretro buildbot job (tools/libretro-ci/README.md).
#
# usage: tools/libretro-ci/check_core.sh <core> <linux|android|windows|macos>
#
# linux, android: DT_NEEDED names only system libraries (no libstdc++, libgcc_s or libc++_shared: the runtimes are
#   linked in), the exported functions are exactly tools/android/libretro_exports.txt, and (linux) the newest glibc
#   symbol version it needs is printed (with MAX_GLIBC=2.27 in the environment, a newer one fails). android: every
#   PT_LOAD segment is aligned for 16 KB pages.
# windows: the DLL imports only Windows DLLs (no libstdc++-6, libgcc_s or libwinpthread) and exports exactly the list.
# macos: links only system libraries and needs macOS 14.0 or earlier (LC_BUILD_VERSION minos).
# Exit 0 and "check_core: ok" when all hold, else exit 1 with one "FAIL: <reason>" line per failed check.
set -euo pipefail

[ $# -eq 2 ] || { echo "usage: $0 <core> <linux|android|windows|macos>" >&2; exit 2; }
CORE=$1
PLATFORM=$2
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
EXPECTED=$(tr -d '\r' < "$HERE/../android/libretro_exports.txt" | grep -v '^[[:space:]]*$' | LC_ALL=C sort -u)
FAILED=0
fail() {
    echo "FAIL: $*"
    FAILED=1
}
compare_exports() {
    local actual=$1
    if [ "$actual" != "$EXPECTED" ]; then
        local extra missing
        extra=$(LC_ALL=C comm -13 <(echo "$EXPECTED") <(echo "$actual"))
        missing=$(LC_ALL=C comm -23 <(echo "$EXPECTED") <(echo "$actual"))
        fail "exports differ from tools/android/libretro_exports.txt: $(grep -c . <<< "$extra") extra" \
            "($(head -5 <<< "$extra" | tr '\n' ' ')...), $(grep -c . <<< "$missing") missing" \
            "($(head -5 <<< "$missing" | tr '\n' ' '))"
    fi
}

[ -f "$CORE" ] || { echo "FAIL: $CORE: no such file"; exit 1; }
echo "check_core: $CORE ($PLATFORM, $(wc -c < "$CORE") bytes)"

case "$PLATFORM" in
linux | android)
    if [ "$PLATFORM" = linux ]; then
        allowed=" libc.so.6 libm.so.6 libdl.so.2 libpthread.so.0 librt.so.1 ld-linux-x86-64.so.2 ld-linux-aarch64.so.1 "
    else
        allowed=" libc.so libm.so libdl.so liblog.so "
    fi
    needed=$(readelf -d "$CORE" | sed -n 's/.*(NEEDED) *Shared library: *\[\(.*\)\].*/\1/p')
    echo "  needs: $(echo $needed)"
    for lib in $needed; do
        case "$allowed" in
        *" $lib "*) ;;
        *) fail "DT_NEEDED $lib is not a system library (allowed:$allowed)" ;;
        esac
    done
    compare_exports "$(readelf --dyn-syms -W "$CORE" | awk '$4 == "FUNC" && $5 == "GLOBAL" && $7 != "UND" { print $8 }' |
        sed 's/@.*//' | LC_ALL=C sort -u)"
    if [ "$PLATFORM" = linux ]; then
        glibc=$(readelf --dyn-syms -W "$CORE" | grep -oE 'GLIBC_[0-9]+(\.[0-9]+)*' | sort -t_ -k2 -V -u | tail -1)
        echo "  newest glibc symbol version: ${glibc:-none}"
        if [ -n "${MAX_GLIBC:-}" ] && [ -n "$glibc" ]; then
            needed=${glibc#GLIBC_}
            if [ "$(printf '%s\n%s\n' "$needed" "$MAX_GLIBC" | sort -V | tail -1)" != "$MAX_GLIBC" ]; then
                fail "needs glibc $needed, newer than MAX_GLIBC $MAX_GLIBC"
            fi
        fi
    else
        while read -r align; do
            [ $((align)) -ge $((0x4000)) ] || fail "a PT_LOAD segment is aligned to $align (16 KB pages need 0x4000)"
        done < <(readelf -l -W "$CORE" | awk '$1 == "LOAD" { print $NF }')
    fi
    ;;
windows)
    objdump=$(command -v x86_64-w64-mingw32.static-objdump || command -v x86_64-w64-mingw32-objdump || echo objdump)
    imports=$("$objdump" -p "$CORE" | sed -n 's/^[[:space:]]*DLL Name: *//p')
    echo "  imports: $(echo $imports)"
    for dll in $imports; do
        case "${dll,,}" in
        libstdc++* | libgcc* | libwinpthread* | libc++* | libunwind*) fail "imports $dll (the runtime is not linked in)" ;;
        kernel32.dll | user32.dll | advapi32.dll | ole32.dll | shell32.dll | msvcrt.dll | ucrtbase.dll | ntdll.dll | \
            api-ms-win-* | ws2_32.dll | bcrypt.dll | dbghelp.dll | winmm.dll | gdi32.dll | shlwapi.dll) ;;
        *) fail "imports $dll, not a Windows system DLL" ;;
        esac
    done
    compare_exports "$("$objdump" -p "$CORE" | awk '/^\[Ordinal\/Name Pointer\] Table/ { t = 1; next } t && NF == 0 { t = 0 }
        t && /\]/ { print $NF }' | LC_ALL=C sort -u)"
    ;;
macos)
    # otool -L lists the dylib's own install name (LC_ID_DYLIB) first: not a dependency
    id=$(otool -D "$CORE" | tail -n +2)
    libs=$(otool -L "$CORE" | tail -n +2 | awk '{ print $1 }' | grep -vxF "${id:-//}" || true)
    echo "  links: $(echo $libs)"
    for lib in $libs; do
        case "$lib" in
        /usr/lib/* | /System/Library/*) ;;
        *) fail "links $lib, not a system library" ;;
        esac
    done
    minos=$(otool -l "$CORE" | awk '/LC_BUILD_VERSION/ { b = 1 } b && $1 == "minos" { print $2; exit }')
    echo "  minimum macOS: ${minos:-unknown}"
    if [ -z "$minos" ] || [ "$(printf '%s\n14.0\n' "$minos" | sort -V | tail -1)" != "14.0" ]; then
        fail "needs macOS ${minos:-unknown}, later than 14.0"
    fi
    compare_exports "$(nm -gU "$CORE" | awk '$2 == "T" { sub(/^_/, "", $3); print $3 }' | LC_ALL=C sort -u)"
    ;;
*)
    echo "usage: $0 <core> <linux|android|windows|macos>" >&2
    exit 2
    ;;
esac

if [ "$FAILED" -ne 0 ]; then
    exit 1
fi
echo "check_core: ok"
