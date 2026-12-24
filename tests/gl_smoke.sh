#!/usr/bin/env bash
# A smoke run of the core on OpenGL through brimir_vkhost --opengl, with the stand-in BIOS of tests/stub_ipl.py (CI has
# no BIOS: the real one is copyrighted). The stand-in shows one red frame after another, drawn by VDP2; the host checks
# with the BIOS menu (tests/gl_checks.cmake, ctest brimir_vkhost_opengl) need the real BIOS and run locally.
#
#   bash tests/gl_smoke.sh <brimir_vkhost> <stand-in BIOS under a name the core looks for: mpr-17933.bin> [work dir]
#
# Four runs, each must exit 0 with the host's GL counters at 0 (tests/gl_checks.cmake, check_gl_counters):
# - compute: the OpenGL VDP2 renderer on the compute frame output, every frame a hardware frame (read back from the
#   frontend's framebuffer), the device report "renderer opengl", none of a degraded run's lines; frame 0 red;
# - compare: --compare opengl, every frame identical to the software renderer's;
# - draw-only: --fake-gl-version 3.3, the software renderer's frames through the blit, equal to the compute run's;
# - none: --fake-gl-version 2.1, no frame presented, logged.
# A software fallback fails the compute and compare runs: its frames are not hardware frames and it logs no "OpenGL VDP2
# renderer active".

set -uo pipefail

if [ $# -lt 2 ] || [ $# -gt 3 ]; then
    echo "usage: gl_smoke.sh <brimir_vkhost> <stand-in BIOS> [work dir]" >&2
    exit 2
fi
vkhost=$1
bios=$2
work=${3:-$(mktemp -d)}
mkdir -p "$work"
frames=60

fail() {
    echo "gl_smoke: $1: $2"
    if [ -f "$work/$1.log" ]; then
        echo "--- $1: brimir_vkhost stderr ---"
        cat "$work/$1.log"
    fi
    exit 1
}

# run <name> <args...>: brimir_vkhost with the stand-in BIOS; stdout (frame hashes, Ymir's log) into <name>.out, stderr
# into <name>.log; the exit code must be 0.
run() {
    local name=$1
    shift
    "$vkhost" --bios "$bios" --warmup 10 --frames "$frames" "$@" > "$work/$name.out" 2> "$work/$name.log"
    local code=$?
    [ "$code" -eq 0 ] || fail "$name" "brimir_vkhost exited with $code"
    echo "gl_smoke: $name: exit 0"
}

need() {
    grep -Eq -- "$2" "$work/$1.log" || fail "$1" "expected '$2' in the log"
}

deny() {
    if grep -Eq -- "$2" "$work/$1.log"; then
        fail "$1" "unexpected '$2' in the log"
    fi
}

counters() {
    local field
    for field in "debug-output errors" "hidden-frame draws" "hidden-frame frontend framebuffer binds" \
                 "hidden-frame presents" "GL calls outside retro_run and the context callbacks" "unwrapped functions" \
                 "GL 4\\.x calls under an older fake version"; do
        need "$1" "vkhost: opengl: .*$field 0([^0-9]|\$)"
    done
    # One context, the core made GL calls (in "none" too: context_reset reads the version), debug output on
    local context="vkhost: opengl: context resets 1 \\(0 without context_destroy\\)"
    need "$1" "$context, core GL calls [1-9][0-9]* .*debug output on"
    deny "$1" "vkhost: problem:"
    deny "$1" "OpenGL: error flags the frontend left set"
}

hashes() {
    grep -E '^frame [0-9]+ [0-9]+x[0-9]+ [0-9a-f]+' "$work/$1.out"
}

# The OpenGL VDP2 renderer on the compute frame output
run compute --opengl --hash --dump-dir "$work/dump" --dump-frame 0
counters compute
need compute "vkhost: SET_HW_RENDER OpenGL core 4\\.3 accepted"
need compute "OpenGL frame output ready"
need compute "OpenGL VDP2 renderer active"
need compute "recorded $frames frames \\($frames hardware\\)"
need compute "Device report: renderer opengl; .*fallback \"none\""
need compute "vkhost: opengl: .*hidden frames without GL work 0([^0-9]|\$)"
for regex in "falling back to software" "frontend video driver is not OpenGL" "OpenGL context unusable" \
             "using draw-only frame output" "OpenGL frame output failed" "OpenGL VDP2 renderer (unavailable|off)"; do
    deny compute "$regex"
done
count=$(hashes compute | wc -l)
[ "$count" -eq "$frames" ] || fail compute "$count frame hashes, expected $frames"
# The stand-in's back screen (RGB555 0x001F): the frame's last pixel is 248,0,0 in the PPM
pixel=$(tail -c 3 "$work/dump/frame_00000.ppm" 2>/dev/null | od -An -tu1 | tr -s ' ' | sed 's/^ //;s/ $//')
[ "$pixel" = "248 0 0" ] || fail compute "frame 0's last pixel is '$pixel', expected '248 0 0' (the stand-in's red)"
grep -E -m 1 'Device report: ' "$work/compute.log"

# The same against the software renderer
run compare --compare opengl
cat "$work/compare.out" >> "$work/compare.log" # the comparison reports on stdout
need compare "compare: OK, $frames frames identical \\(software vs opengl VDP2 renderer: $frames hardware frames"
grep -E -m 1 '^compare: OK' "$work/compare.log"

# An older context: draw-only, the software renderer's frames through the blit (with GL 3.3 alone)
run draw_only --opengl --hash --fake-gl-version 3.3
counters draw_only
need draw_only "OpenGL compute frame output unavailable \\(OpenGL 3\\.3 < 4\\.3\\); using draw-only frame output"
need draw_only "recorded $frames frames \\($frames hardware\\)"
need draw_only "Device report: renderer software; .*fallback \"OpenGL 3\\.3 < 4\\.3\""
deny draw_only "OpenGL VDP2 renderer active"
deny draw_only "OpenGL frame output (ready|failed)"
[ "$(hashes draw_only)" = "$(hashes compute)" ] || fail draw_only "the frames differ from the compute run's"

# Older still: no usable context, no frame presented
run none --opengl --hash --fake-gl-version 2.1
counters none
need none "OpenGL context unusable, no frames presented: OpenGL 2\\.1 < 4\\.3; presenting needs OpenGL 3\\.3"
need none "recorded 0 frames \\(0 hardware\\)"
need none "core GL calls [0-9]+ \\(retro_run 0, "

echo "gl_smoke: OK (compute, compare, draw-only, none; $frames frames each)"
