#!/usr/bin/env bash
# Checks of tests/stub_ipl.py (the stand-in BIOS): it writes a new 512 KiB file, and refuses an existing file (a real
# BIOS dump under the stand-in's name must survive) and any path under tests/fixtures (where real BIOS dumps live),
# creating nothing there.
#
#   bash tests/test_stub_ipl.sh

set -uo pipefail

here=$(cd "$(dirname "$0")" && pwd)
script="$here/stub_ipl.py"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
failures=0

fail() {
    echo "test_stub_ipl: FAIL: $1"
    failures=$((failures + 1))
}

# A new file: written, 512 KiB
if python3 "$script" "$work/mpr-17933.bin" > "$work/new.log" 2>&1; then
    size=$(wc -c < "$work/mpr-17933.bin")
    [ "$size" -eq 524288 ] || fail "new file: $size bytes, expected 524288"
else
    fail "new file: exit $? ($(cat "$work/new.log"))"
fi

# An existing file: refused with a message, left as it was
printf 'a real BIOS dump' > "$work/existing.bin"
if python3 "$script" "$work/existing.bin" > "$work/existing.log" 2>&1; then
    fail "existing file: written over (exit 0)"
fi
printf 'a real BIOS dump' | cmp -s - "$work/existing.bin" || fail "existing file: its contents changed"
grep -q "exists" "$work/existing.log" || fail "existing file: no message saying it exists ($(cat "$work/existing.log"))"

# A path under tests/fixtures: refused, nothing created (a name no real file has, so the check is not the one above)
target="$here/fixtures/stub_ipl_test_$$.bin"
if python3 "$script" "$target" > "$work/fixtures.log" 2>&1; then
    fail "tests/fixtures: written (exit 0)"
fi
if [ -e "$target" ]; then
    fail "tests/fixtures: $target created"
    rm -f "$target"
fi
grep -q "tests/fixtures" "$work/fixtures.log" ||
    fail "tests/fixtures: no message naming it ($(cat "$work/fixtures.log"))"
# ... also through a path that only resolves there (a symbolic link to it)
ln -s "$here/fixtures" "$work/link"
if python3 "$script" "$work/link/stub_ipl_test_$$.bin" > "$work/link.log" 2>&1; then
    fail "tests/fixtures through a link: written (exit 0)"
fi
if [ -e "$target" ]; then
    fail "tests/fixtures through a link: $target created"
    rm -f "$target"
fi

if [ "$failures" -ne 0 ]; then
    echo "test_stub_ipl: $failures failure(s)"
    exit 1
fi
echo "test_stub_ipl: OK"
