// Brimir - headless frame benchmark
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
// Runs real content without a frontend and reports host ms/frame plus the
// share of time spent in each SH-2. See tools/README.md for usage.

#include <brimir/core_wrapper.hpp>
#include <brimir/jit/a64_executor.hpp>
#include <brimir/jit/compile_worker.hpp>
#include <brimir/jit/executor.hpp>
#include <brimir/lockstep.hpp>

#include "bench_sweep.hpp"
#include "frame_hash.hpp"
#include "stream_hash.hpp"
#ifdef BRIMIR_BENCH_TRACE
#include "bench_trace.hpp"

#include <stv/stv_cartridge.hpp>
#include <stv/stv_game_db.hpp>
#endif

#include <stv/stv_state.hpp>

#include <ymir/savestate/savestate.hpp>
#include <ymir/sys/saturn.hpp>
#include <ymir/util/date_time.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <random>
#include <string>
#include <system_error>
#include <vector>

namespace {

struct Args {
    std::string bios;
    std::string game;
    std::string state;
    std::string dumpState;
    std::string systemDir;
    int dumpAt = -1;
    int lockstep = -1;
    int lockstepReload = 0; // --lockstep-reload K (0 = off)
    int frames = 1800;
    int warmup = 120;
    bool sh2Jit = false;
    bool jitSyncCompile = false; // --jit-sync-compile: the JIT core compiles without a worker thread
    bool cdPreload = true;     // the core's default (brimir_cd_preload enabled)
    bool threadedVdp = true;   // the core's default; --no-threaded-vdp renders VDP1/VDP2 on the emulation thread
    bool threadedScsp = false; // --threaded-scsp: the SCSP on its own thread (brimir_threaded_scsp)
    bool sh2Cache = false;     // --sh2-cache: SH-2 cache emulation (brimir_sh2_cache)
    bool vertexTracking = false; // --vertex-tracking: recover the VDP1 vertices' fractions (ymir::sh2::VertexTracker)
    std::string cornerLog;     // --corner-log <file>
    bool hash = false;         // --hash: print a frame hash per measured frame
    bool audioHash = false;    // --audio-hash: print a hash of each measured frame's PCM output
    int saveStateEvery = 0;    // --save-state-every N <dir>: write the core state after every Nth measured frame
    std::string saveStateDir;
    int screenshotEvery = 0;   // --screenshot-every N <dir>: write a PNG of the output frame after every Nth frame
    std::string screenshotDir;
    std::string inputScriptSpec; // --input-script <spec>: port 1 Control Pad presses (tools/bench_sweep.hpp)
    brimir_tools::InputScript inputScript;
    std::string sweepSummary;  // --sweep-summary <file>: JSON summary of the run
    bool profiling = true;     // --no-profiling: only the frame times, without the cost of timing each CPU slice
    bool fixedRtc = false;     // --fixed-rtc: process on UTC; without --state, RTC on the virtual clock at the lockstep date
    bool widescreen = false;   // --widescreen: the Widescreen Hack option on (brimir_widescreen_hack)
    bool backendGiven = false; // --jit-backend given explicitly
    brimir::jit::BackendKind backend = brimir::jit::CoreBackend();
    bool framesGiven = false; // --frames/--warmup given explicitly (rejected with --lockstep)
    bool warmupGiven = false;
#ifdef BRIMIR_BENCH_TRACE
    std::string traceMsh2;  // --trace-msh2 <file>
    std::string traceIo;    // --trace-io <file>
    int traceMsh2First = 0; // --trace-msh2-frames A-B: the instruction trace covers frames A..B
    int traceMsh2Last = -1; // -1: to the end
#endif
};

enum class ParseResult { Ok, Help, Error };

void PrintUsage(std::FILE* out) {
    std::fputs(
        "Usage: brimir_bench --bios <file> [--game <cue|chd|ccd|mds|iso|m3u>] [--system-dir <dir>]\n"
        "       brimir_bench --game <cue|chd|ccd|mds|iso|m3u> --system-dir <dir>   (BIOS chosen as brimir_bios=auto)\n"
        "                    [--state <file>] [--frames N] [--warmup N] [--sh2-jit [--jit-backend ir|x64|a64] [--jit-sync-compile]]\n"
        "       brimir_bench --bios <file> [--game <file>] [--system-dir <dir>] [--state <file>]\n"
        "                    [--sh2-jit [--jit-backend ir|x64|a64] [--jit-sync-compile]] --dump-at N --dump-state <file>\n"
        "       brimir_bench --bios <file> [--game <file>] [--system-dir <dir>] [--state <file>]\n"
        "                    --lockstep N [--lockstep-reload K] [--jit-backend ir|x64|a64] [--jit-sync-compile]\n"
        "       (all forms also accept --no-cd-preload and --no-threaded-vdp; the first form also --hash,\n"
        "       --audio-hash, --save-state-every N <dir>, --fixed-rtc, --screenshot-every N <dir>,\n"
        "       --input-script <spec> and --sweep-summary <file>)\n"
        "       brimir_bench --help\n"
        "\n"
        "  --bios        Saturn BIOS image (required, except for an ST-V game, or a disc with --system-dir: then\n"
        "                the BIOS is chosen as the core's brimir_bios=auto does, by the disc's region, from the\n"
        "                BIOS files in --system-dir)\n"
        "  --game        disc image to load (omit to benchmark the BIOS menu), or an ST-V ROM set (.zip, .7z), which\n"
        "                takes its BIOS from --system-dir (MAME's ST-V BIOS file names, e.g. epr-20091.ic8)\n"
        "  --system-dir  directory holding brimir_saturn_rtc_<jp|us_eu>.smpc (BIOS language/clock\n"
        "                settings). The suffix follows the BIOS region, so a configured file is\n"
        "                needed for each BIOS region used. Without one the BIOS stops at its\n"
        "                first-boot setup screen and never boots the disc. The core may write\n"
        "                RTC files back into this directory,\n"
        "                so prefer a scratch copy over the real RetroArch system folder.\n"
        "                Only used with --game. Default: a fresh per-run temp directory\n"
        "                (unconfigured).\n"
        "  --state       save state produced by --dump-state (raw core state data)\n"
        "  --frames      measured frames (default 1800)\n"
        "  --warmup      unmeasured frames before measuring (default 120)\n"
        "  --dump-at     run N frames, write a save state to --dump-state, and exit\n"
        "  --sh2-jit     run both SH-2s through the experimental JIT (default: interpreter)\n"
        "  --no-cd-preload\n"
        "                read the disc image from the file instead of preloading it into RAM\n"
        "                (the brimir_cd_preload core option, enabled by default). Preloading\n"
        "                holds the whole image in memory per core: use this for --lockstep\n"
        "                on hosts with little RAM.\n"
        "  --no-profiling\n"
        "                leave the profiler off: the SH-2 times read 0, but the frame times do not pay for\n"
        "                the two clock reads of every SH-2 slice.\n"
        "  --no-threaded-vdp\n"
        "                render VDP1 and VDP2 on the emulation thread instead of their own threads (the\n"
        "                brimir core's default is threaded). With threaded VDP the emulation thread\n"
        "                waits for the VDP2 thread at the end of the frame, which hides SH-2 gains\n"
        "                from the frame time. --lockstep always runs unthreaded.\n"
        "  --threaded-scsp\n"
        "                run the SCSP on its own thread (the brimir_threaded_scsp core option)\n"
        "  --sh2-cache   emulate the SH-2 caches (the brimir_sh2_cache core option; the JIT is not used then)\n"
        "  --vertex-tracking\n"
        "                recover the fractions of the VDP1 vertices that games round away, as the\n"
        "                brimir_vdp1_exact_corners core option does (it needs a GPU renderer to draw with them; here\n"
        "                they cost their time and nothing else changes). Not with --sh2-jit or --lockstep.\n"
        "  --corner-log <file>\n"
        "                with --vertex-tracking: write a 56-byte record per polygon, distorted sprite and line\n"
        "                drawn (frame, address, 16 command words, 8 fractions; tools/perf/corner_log.py reads it)\n"
        "                and print how many corners were recovered\n"
        "  --jit-backend code backend of the JIT: ir (IR interpreter) or x64 (native, x86-64 builds).\n"
        "                Default: x64 when built, else ir. Needs --sh2-jit or --lockstep (applies\n"
        "                to the JIT core).\n"
        "  --jit-sync-compile\n"
        "                compile native code on the emulation thread, as with the brimir_sh2_jit_compile_thread\n"
        "                core option OFF (default: on a worker thread when the CPU has 4+ threads and the\n"
        "                backend is x64). Needs --sh2-jit or --lockstep (applies to the JIT core).\n"
        "  --lockstep    run N frames on a JIT core and an interpreter core side by side and require\n"
        "                identical state after every frame (exit 3 on divergence). Cannot be combined\n"
        "                with --sh2-jit, --frames, --warmup or --dump-at.\n"
        "  --lockstep-reload K\n"
        "                with --lockstep: after every K compared frames, save the interpreter core's\n"
        "                state, run and compare K / 2 more frames, then load the saved state into both\n"
        "                cores and continue (the JIT keeps its compiled code across the load). Replayed\n"
        "                frames count toward N.\n"
        "  --hash        print one line per measured frame, 'frame <i> <w>x<h> <hash>' (64-bit FNV-1a of the\n"
        "                size and XRGB8888 pixels, the same as brimir_vkhost --hash). Not with --lockstep or\n"
        "                --dump-at.\n"
        "  --audio-hash  print one line per measured frame, 'audio <i> <samples> <hash>' (64-bit FNV-1a of the\n"
        "                stereo sample count and the frame's int16 PCM samples, see tools/stream_hash.hpp). The\n"
        "                audio output is drained after every measured frame. Not with --lockstep or --dump-at.\n"
        "  --save-state-every N <dir>\n"
        "                after every Nth measured frame (i = N-1, 2N-1, ...), write the raw core state to\n"
        "                <dir>/frame_<i>.state and print 'state <i> <bytes> <hash>' (64-bit FNV-1a of the state).\n"
        "                <dir> must exist; '-' prints the lines without writing files. N >= 1. Not with\n"
        "                --lockstep or --dump-at.\n"
        "  --fixed-rtc   without --state: run the RTC on the virtual (emulated-time) clock from 1994-11-22\n"
        "                00:00:00 (--lockstep's date) instead of the host clock, so two runs from boot match\n"
        "                (save states included). A save state carries its own RTC time. Not with --lockstep\n"
        "                (which always does this). Also runs the process on UTC (with or without --state), so\n"
        "                the RTC timestamp and the date the guest reads do not depend on the host's time zone:\n"
        "                runs on different hosts and architectures produce the same states.\n"
        "  --widescreen  turn the Widescreen Hack option on (brimir_widescreen_hack) and print the disc's hack.\n"
        "                Every run with a disc prints 'game started after frame <k>' when the BIOS starts the\n"
        "                game (cheats and widescreen hacks apply from the next frame on).\n"
        "  --screenshot-every N <dir>\n"
        "                after every Nth frame (frame k = k + 1 frames run, counted from 0 including the warmup:\n"
        "                k = N-1, 2N-1, ...), write the output frame as RetroArch would show it (after the core's\n"
        "                overscan crop and rotation) to <dir>/f<k>.png. <dir> must exist. N >= 1. Not with\n"
        "                --lockstep or --dump-at.\n"
        "  --input-script <spec>\n"
        "                hold Saturn Control Pad buttons on port 1: button:hold/period items separated by commas,\n"
        "                e.g. start:120/600,a:30/900 = Start is down for 120 frames at the start of every 600\n"
        "                (frames 0-119, 600-719, ...), A for 30 of every 900. Buttons: up down left right start a b\n"
        "                c x y z l r. Frames count from 0 including the warmup. Not with --lockstep or --dump-at.\n"
        "  --sweep-summary <file>\n"
        "                write a JSON summary of the run: frames run, the load error (a failed load also exits\n"
        "                with 2), the longest run of identical frames (start, length), the audio peak and longest\n"
        "                silent stretch (|sample| <= 16), the final master/slave SH-2 PC, wall seconds, the BIOS\n"
        "                file and the cartridge inserted. Not with --lockstep or --dump-at.\n"
        "  The three sweep options also run the frame loop without the warmup (--warmup 0) unless --warmup is given,\n"
        "  so frame numbers count from the first frame.\n"
#ifdef BRIMIR_BENCH_TRACE
        "  --trace-msh2 <file>\n"
        "                write '<frame> <PC hex8>' per master SH-2 instruction (warmup and measured frames,\n"
        "                or --dump-at's). Interpreter only. Builds with BRIMIR_TRACE or BRIMIR_BUILD_TESTS.\n"
        "  --trace-msh2-frames A-B\n"
        "                limit --trace-msh2 to frames A..B (from 0; the trace is ~2 MB per frame)\n"
        "  --trace-io <file>\n"
        "                write '<frame> <PC hex8> <R|W><8|16|32> <addr hex8> <value hex>' per master SH-2 (or\n"
        "                SH-2 DMA) access to SMPC, SCU registers, IOGA, 0x05000000-0x058FFFFF (A-bus CS2, CD\n"
        "                block) and the cartridge beyond the game's ROM data (tools/bench_trace.hpp)\n"
#endif
        "  --help, -h    show this help\n"
        "\n"
        "Backup RAM (.srm) and cartridge RAM (.cart) go to a fresh temp directory that is\n"
        "removed on exit, so every run starts from the same state.\n",
        out);
}

bool ParseInt(const char* text, int& out) {
    char* end = nullptr;
    const long value = std::strtol(text, &end, 10);
    if (end == text || *end != '\0' || value < 0 || value > 10'000'000) {
        return false;
    }
    out = static_cast<int>(value);
    return true;
}

ParseResult ParseArgs(int argc, char** argv, Args& args) {
    for (int i = 1; i < argc; ++i) {
        const std::string opt = argv[i];
        if (opt == "--help" || opt == "-h") {
            return ParseResult::Help;
        }
    }
    for (int i = 1; i < argc; ++i) {
        const std::string opt = argv[i];
        if (opt == "--sh2-jit") { // options without a value
            args.sh2Jit = true;
            continue;
        }
        if (opt == "--jit-sync-compile") {
            args.jitSyncCompile = true;
            continue;
        }
        if (opt == "--no-cd-preload") {
            args.cdPreload = false;
            continue;
        }
        if (opt == "--no-threaded-vdp") {
            args.threadedVdp = false;
            continue;
        }
        if (opt == "--threaded-scsp") {
            args.threadedScsp = true;
            continue;
        }
        if (opt == "--sh2-cache") {
            args.sh2Cache = true;
            continue;
        }
        if (opt == "--vertex-tracking") {
            args.vertexTracking = true;
            continue;
        }
        if (opt == "--hash") {
            args.hash = true;
            continue;
        }
        if (opt == "--audio-hash") {
            args.audioHash = true;
            continue;
        }
        if (opt == "--no-profiling") {
            args.profiling = false;
            continue;
        }
        if (opt == "--fixed-rtc") {
            args.fixedRtc = true;
            continue;
        }
        if (opt == "--widescreen") {
            args.widescreen = true;
            continue;
        }
        if (opt == "--save-state-every") { // two values: N and the directory
            if (i + 2 >= argc) {
                std::fprintf(stderr, "--save-state-every needs N and a directory\n");
                return ParseResult::Error;
            }
            if (!ParseInt(argv[i + 1], args.saveStateEvery) || args.saveStateEvery == 0) {
                std::fprintf(stderr, "Invalid --save-state-every value: %s\n", argv[i + 1]);
                return ParseResult::Error;
            }
            args.saveStateDir = argv[i + 2];
            i += 2;
            continue;
        }
        if (opt == "--screenshot-every") { // two values: N and the directory
            if (i + 2 >= argc) {
                std::fprintf(stderr, "--screenshot-every needs N and a directory\n");
                return ParseResult::Error;
            }
            if (!ParseInt(argv[i + 1], args.screenshotEvery) || args.screenshotEvery == 0) {
                std::fprintf(stderr, "Invalid --screenshot-every value: %s\n", argv[i + 1]);
                return ParseResult::Error;
            }
            args.screenshotDir = argv[i + 2];
            i += 2;
            continue;
        }
        if (i + 1 >= argc) {
            std::fprintf(stderr, "Missing value for %s\n", opt.c_str());
            return ParseResult::Error;
        }
        const char* value = argv[++i];
        if (opt == "--bios") {
            args.bios = value;
        } else if (opt == "--game") {
            args.game = value;
        } else if (opt == "--system-dir") {
            args.systemDir = value;
        } else if (opt == "--input-script") {
            std::string error;
            if (!brimir_tools::ParseInputScript(value, args.inputScript, error)) {
                std::fprintf(stderr, "Invalid --input-script value: %s\n", error.c_str());
                return ParseResult::Error;
            }
            args.inputScriptSpec = value;
        } else if (opt == "--sweep-summary") {
            args.sweepSummary = value;
        } else if (opt == "--state") {
            args.state = value;
        } else if (opt == "--corner-log") {
            args.cornerLog = value;
        } else if (opt == "--dump-state") {
            args.dumpState = value;
        } else if (opt == "--dump-at") {
            if (!ParseInt(value, args.dumpAt)) {
                std::fprintf(stderr, "Invalid --dump-at value: %s\n", value);
                return ParseResult::Error;
            }
        } else if (opt == "--frames") {
            args.framesGiven = true;
            if (!ParseInt(value, args.frames) || args.frames == 0) {
                std::fprintf(stderr, "Invalid --frames value: %s\n", value);
                return ParseResult::Error;
            }
        } else if (opt == "--lockstep") {
            if (!ParseInt(value, args.lockstep) || args.lockstep == 0) {
                std::fprintf(stderr, "Invalid --lockstep value: %s\n", value);
                return ParseResult::Error;
            }
        } else if (opt == "--lockstep-reload") {
            if (!ParseInt(value, args.lockstepReload) || args.lockstepReload == 0) {
                std::fprintf(stderr, "Invalid --lockstep-reload value: %s\n", value);
                return ParseResult::Error;
            }
        } else if (opt == "--jit-backend") {
            args.backendGiven = true;
            if (!brimir::jit::ParseBackend(value, args.backend)) {
                std::fprintf(stderr, "Invalid --jit-backend value: %s (expected ir, x64 or a64)\n", value);
                return ParseResult::Error;
            }
            if (!brimir::jit::IsBackendAvailable(args.backend)) {
                std::fprintf(stderr, "--jit-backend %s is not available in this build\n", value);
                return ParseResult::Error;
            }
        } else if (opt == "--warmup") {
            args.warmupGiven = true;
            if (!ParseInt(value, args.warmup)) {
                std::fprintf(stderr, "Invalid --warmup value: %s\n", value);
                return ParseResult::Error;
            }
#ifdef BRIMIR_BENCH_TRACE
        } else if (opt == "--trace-msh2") {
            args.traceMsh2 = value;
        } else if (opt == "--trace-io") {
            args.traceIo = value;
        } else if (opt == "--trace-msh2-frames") {
            const std::string range = value;
            const size_t dash = range.find('-');
            if (dash == std::string::npos || !ParseInt(range.substr(0, dash).c_str(), args.traceMsh2First) ||
                !ParseInt(range.substr(dash + 1).c_str(), args.traceMsh2Last) ||
                args.traceMsh2Last < args.traceMsh2First) {
                std::fprintf(stderr, "Invalid --trace-msh2-frames value: %s (expected A-B, A <= B)\n", value);
                return ParseResult::Error;
            }
#endif
        } else {
            std::fprintf(stderr, "Unknown option: %s\n", opt.c_str());
            return ParseResult::Error;
        }
    }
    // An ST-V set brings its own BIOS (from --system-dir); everything else needs a Saturn BIOS
    const bool stvGame =
        !args.game.empty() &&
        brimir::CoreWrapper::DetectContent(args.game.c_str()).kind != brimir::stv::DetectKind::NotArchive;
    // A disc without --bios gets the BIOS of its region from --system-dir (brimir_bios=auto)
    if (args.bios.empty() && !stvGame && (args.game.empty() || args.systemDir.empty())) {
        std::fprintf(stderr, args.game.empty() ? "--bios is required\n"
                                               : "--bios is required, or --system-dir with the BIOS files for the "
                                                 "automatic choice\n");
        return ParseResult::Error;
    }
    const bool sweepOptions =
        args.screenshotEvery > 0 || !args.inputScriptSpec.empty() || !args.sweepSummary.empty();
    if (sweepOptions && (args.lockstep >= 0 || args.dumpAt >= 0)) {
        std::fprintf(stderr, "--screenshot-every, --input-script and --sweep-summary cannot be combined with "
                             "--lockstep or --dump-at\n");
        return ParseResult::Error;
    }
    if (sweepOptions && !args.warmupGiven) {
        args.warmup = 0; // frame numbers count from the first frame
    }
    if ((args.dumpAt >= 0) != !args.dumpState.empty()) {
        std::fprintf(stderr, "--dump-at and --dump-state must be used together\n");
        return ParseResult::Error;
    }
    if (args.lockstep >= 0 && args.dumpAt >= 0) {
        std::fprintf(stderr, "--lockstep cannot be combined with --dump-at\n");
        return ParseResult::Error;
    }
    // Lockstep always runs one JIT core and one interpreter core for exactly N frames, so these
    // options would otherwise be silently ignored.
    if (args.lockstep >= 0 && (args.sh2Jit || args.framesGiven || args.warmupGiven)) {
        std::fprintf(stderr, "--lockstep cannot be combined with --sh2-jit, --frames or --warmup\n");
        return ParseResult::Error;
    }
    if (args.vertexTracking && (args.sh2Jit || args.lockstep >= 0)) {
        std::fprintf(stderr, "--vertex-tracking cannot be combined with --sh2-jit or --lockstep\n");
        return ParseResult::Error;
    }
    if (!args.cornerLog.empty() && !args.vertexTracking) {
        std::fprintf(stderr, "--corner-log needs --vertex-tracking\n");
        return ParseResult::Error;
    }
    if (args.hash && (args.lockstep >= 0 || args.dumpAt >= 0)) {
        std::fprintf(stderr, "--hash cannot be combined with --lockstep or --dump-at\n");
        return ParseResult::Error;
    }
    if (args.fixedRtc && args.lockstep >= 0) {
        std::fprintf(stderr, "--fixed-rtc cannot be combined with --lockstep\n");
        return ParseResult::Error;
    }
    if ((args.audioHash || args.saveStateEvery > 0) && (args.lockstep >= 0 || args.dumpAt >= 0)) {
        std::fprintf(stderr, "--audio-hash and --save-state-every cannot be combined with --lockstep or --dump-at\n");
        return ParseResult::Error;
    }
    if (args.lockstepReload > 0 && args.lockstep < 0) {
        std::fprintf(stderr, "--lockstep-reload needs --lockstep\n");
        return ParseResult::Error;
    }
    if (args.backendGiven && !args.sh2Jit && args.lockstep < 0) {
        std::fprintf(stderr, "--jit-backend needs --sh2-jit or --lockstep\n");
        return ParseResult::Error;
    }
    if (args.jitSyncCompile && !args.sh2Jit && args.lockstep < 0) {
        std::fprintf(stderr, "--jit-sync-compile needs --sh2-jit or --lockstep\n");
        return ParseResult::Error;
    }
#ifdef BRIMIR_BENCH_TRACE
    const bool tracing = !args.traceMsh2.empty() || !args.traceIo.empty();
    if (tracing && (args.sh2Jit || args.lockstep >= 0)) {
        std::fprintf(stderr, "--trace-msh2 and --trace-io cannot be combined with --sh2-jit or --lockstep\n");
        return ParseResult::Error;
    }
    if (args.traceMsh2Last >= 0 && args.traceMsh2.empty()) {
        std::fprintf(stderr, "--trace-msh2-frames needs --trace-msh2\n");
        return ParseResult::Error;
    }
#endif
    return ParseResult::Ok;
}

bool ReadFile(const std::string& path, std::vector<uint8_t>& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

double Percentile(std::vector<double> sorted, double p) {
    std::sort(sorted.begin(), sorted.end());
    const size_t index = static_cast<size_t>(p * static_cast<double>(sorted.size() - 1) + 0.5);
    return sorted[std::min(index, sorted.size() - 1)];
}

double AvgMs(const brimir::Profiler& profiler, const char* name) {
    const auto timing = profiler.GetTiming(name);
    return timing ? timing->avgMs() : 0.0;
}

// Creates a fresh, uniquely named directory under <temp>/brimir_bench for this
// run's backup RAM (.srm) and cartridge RAM (.cart). Returns false on error.
bool CreateRunDirectory(std::filesystem::path& out) {
    std::error_code ec;
    const auto temp = std::filesystem::temp_directory_path(ec);
    if (ec) {
        std::fprintf(stderr, "Cannot determine the temp directory: %s\n", ec.message().c_str());
        return false;
    }
    const auto base = temp / "brimir_bench";
    std::filesystem::create_directories(base, ec);
    if (ec) {
        std::fprintf(stderr, "Cannot create %s: %s\n", base.string().c_str(), ec.message().c_str());
        return false;
    }
    std::random_device rd;
    const auto now = static_cast<unsigned long long>(
        std::chrono::system_clock::now().time_since_epoch().count());
    for (int attempt = 0; attempt < 16; ++attempt) {
        const unsigned long long nonce = (static_cast<unsigned long long>(rd()) << 32) ^ rd() ^ now;
        char name[40];
        std::snprintf(name, sizeof(name), "run-%016llx", nonce);
        const auto dir = base / name;
        // create_directory returns false (without error) if it already exists.
        if (std::filesystem::create_directory(dir, ec)) {
            out = dir;
            return true;
        }
        if (ec) {
            std::fprintf(stderr, "Cannot create %s: %s\n", dir.string().c_str(), ec.message().c_str());
            return false;
        }
    }
    std::fprintf(stderr, "Cannot create a unique run directory under %s\n", base.string().c_str());
    return false;
}

// The core converts the RTC between wall-clock dates and timestamps with the C library's mktime/localtime, so the
// timestamp held in the RTC (and in save states) and the date the guest reads follow the host's time zone rules (glibc
// applies Brazil's 1994 daylight saving time, the MSVC runtime the current year's rules). Running the process on UTC
// makes both the same on every host. Only the bench does this: the core keeps following the user's local time.
void PinUtcTimeZone() {
#ifdef _WIN32
    _putenv_s("TZ", "UTC0");
    _tzset();
#else
    setenv("TZ", "UTC0", 1);
    tzset();
#endif
}

// What the sweep summary reports about loading
struct RunInfo {
    std::string loadError;
    std::string bios; // the BIOS file used (--bios, the automatic choice or the ST-V set's description)
    std::string cartridge = "none";
    std::string cartridgeMessage;
};
RunInfo g_runInfo;

void WriteExceptionSummary(const Args& args, const char* what);

int Run(const Args& args, const std::filesystem::path& saveDir, const std::filesystem::path& systemDir);

} // namespace

int main(int argc, char** argv) {
    Args args;
    switch (ParseArgs(argc, argv, args)) {
    case ParseResult::Help:
        PrintUsage(stdout);
        return 0;
    case ParseResult::Error:
        PrintUsage(stderr);
        return 1;
    case ParseResult::Ok:
        break;
    }
    if (args.fixedRtc) {
        PinUtcTimeZone();
    }

    if (!args.systemDir.empty()) {
        std::error_code ec;
        if (!std::filesystem::is_directory(args.systemDir, ec)) {
            std::fprintf(stderr, "--system-dir is not an existing directory: %s\n", args.systemDir.c_str());
            return 2;
        }
    }
    if (args.saveStateEvery > 0 && args.saveStateDir != "-") {
        std::error_code ec;
        if (!std::filesystem::is_directory(args.saveStateDir, ec)) {
            std::fprintf(stderr, "--save-state-every directory does not exist: %s\n", args.saveStateDir.c_str());
            return 2;
        }
    }

    if (args.screenshotEvery > 0) {
        std::error_code ec;
        if (!std::filesystem::is_directory(args.screenshotDir, ec)) {
            std::fprintf(stderr, "--screenshot-every directory does not exist: %s\n", args.screenshotDir.c_str());
            return 2;
        }
    }

    std::filesystem::path runDir;
    if (!CreateRunDirectory(runDir)) {
        return 2;
    }
    // Removes runDir on every exit path, including exceptions from Run.
    struct RunDirGuard {
        const std::filesystem::path& dir;
        ~RunDirGuard() {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
            if (ec) {
                std::fprintf(stderr, "Warning: could not remove %s: %s\n", dir.string().c_str(),
                             ec.message().c_str());
            }
        }
    } runDirGuard{runDir};
    const std::filesystem::path systemDir = args.systemDir.empty() ? runDir : std::filesystem::path(args.systemDir);

    // The core is destroyed inside Run (also during unwinding), so any files
    // it writes on shutdown land in runDir before it is removed.
    try {
        return Run(args, runDir, systemDir);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Error: %s\n", e.what());
        WriteExceptionSummary(args, e.what());
        return 2;
    } catch (...) {
        std::fprintf(stderr, "Error: unknown exception\n");
        WriteExceptionSummary(args, "unknown exception");
        return 2;
    }
}

namespace {

// Writes the --sweep-summary file; false (message printed) when it cannot be written.
bool WriteSweepSummary(const Args& args, const brimir_tools::SweepSummary& summary) {
    std::ofstream out(args.sweepSummary, std::ios::binary | std::ios::trunc);
    out << brimir_tools::FormatSweepSummary(summary);
    out.close();
    if (!out) {
        std::fprintf(stderr, "Failed to write %s\n", args.sweepSummary.c_str());
        return false;
    }
    return true;
}

// An exception that ended the run: no frame counts, the exception text as the error
void WriteExceptionSummary(const Args& args, const char* what) {
    if (args.sweepSummary.empty()) {
        return;
    }
    brimir_tools::SweepSummary summary;
    summary.loadError = std::string("exception: ") + what;
    summary.bios = g_runInfo.bios;
    WriteSweepSummary(args, summary);
}

// Prints a load failure, keeps it for the summary and returns the exit code
int LoadFailure(const std::string& message) {
    std::fprintf(stderr, "%s\n", message.c_str());
    g_runInfo.loadError = message;
    return 2;
}

// Initializes `core` and loads BIOS, game and save state per `args`. Returns 0 or exit code 2.
int LoadContent(brimir::CoreWrapper& core, const Args& args, const std::filesystem::path& saveDir,
                const std::filesystem::path& systemDir, bool sh2Jit, bool lockstepCore) {
    if (sh2Jit) {
        core.SetSH2JitBackend(args.backend);
        core.SetSH2JitCompileThread(!args.jitSyncCompile);
    }
    core.SetSH2JitEnabled(sh2Jit);
    if (!core.Initialize()) {
        return LoadFailure("Failed to initialize the core");
    }
    if (!args.bios.empty()) {
        if (!core.LoadIPLFromFile(args.bios.c_str())) {
            return LoadFailure("Failed to load BIOS: " + args.bios);
        }
        g_runInfo.bios = std::filesystem::path(args.bios).filename().string();
    } else if (!args.game.empty() &&
               brimir::CoreWrapper::DetectContent(args.game.c_str()).kind == brimir::stv::DetectKind::NotArchive) {
        // As the core's brimir_bios=auto (retro_load_game): the BIOS of the disc's region from the system directory
        const std::string systemStr = systemDir.string();
        const brimir::DiscRegion region =
            brimir::DiscRegionFromAreaCodes(core.ReadContentAreaCodes(args.game.c_str()));
        const std::string chosen = core.LoadAutoIPL(systemStr.c_str(), region);
        if (chosen.empty()) {
            return LoadFailure("Failed to load a BIOS automatically from " + systemStr);
        }
        g_runInfo.bios = chosen;
    }

    if (!args.game.empty()) {
        const std::string saveStr = saveDir.string();
        const std::string systemStr = systemDir.string();
        core.SetDiscPreloadEnabled(args.cdPreload);
        core.SetSH2CacheEmulation(args.sh2Cache);
        if (!core.LoadGame(args.game.c_str(), saveStr.c_str(), systemStr.c_str())) {
            return LoadFailure("Failed to load game: " + core.GetLastError());
        }
        if (core.IsSTVLoaded()) {
            g_runInfo.bios = core.GetSTVLoadDescription();
        }
        g_runInfo.cartridge = core.GetCartridgeDescription();
        g_runInfo.cartridgeMessage = core.GetLastCartridgeMessage();
    }

    if (!args.state.empty()) {
        std::vector<uint8_t> data;
        if (!ReadFile(args.state, data) || !core.LoadState(data.data(), data.size())) {
            return LoadFailure("Failed to load save state: " + args.state);
        }
    }

    // After loading: LoadGame turns threaded VDP rendering back on.
    if (lockstepCore) {
        brimir::PrepareLockstepCore(core);
    } else {
        if (!args.threadedVdp) {
            core.SetThreadedVDP1(false);
            core.SetThreadedVDP2(false);
        }
        core.SetThreadedSCSP(args.threadedScsp);
    }
    return 0;
}

// Prints the JIT backend and both executors' counters (totals since the JIT was enabled).
void PrintJitStats(const brimir::CoreWrapper& core) {
    std::printf("SH2 JIT backend: %s\n", brimir::jit::BackendName(core.GetSH2JitBackend()));
    std::printf("SH2 JIT compile : %s\n", core.GetSH2JitCompileWorker() != nullptr ? "worker thread" : "emulation thread");
    for (const bool master : {true, false}) {
        if (const brimir::jit::A64Executor* lean = core.GetA64JitExecutor(master); lean != nullptr) {
            const auto& s = lean->GetStats();
            const auto n = [](uint64_t value) { return static_cast<unsigned long long>(value); };
            std::printf("a64 %-9s: entries %llu  interpreted %llu  sideExits %llu  misses %llu  stale %llu  "
                        "compiled %llu  reused %llu  codeMB %.1f  flushes %llu  compileMs %.1f\n",
                        master ? "master" : "slave", n(s.entries), n(s.interpreted), n(s.sideExits), n(s.misses),
                        n(s.stale), n(s.compiled), n(s.reused), static_cast<double>(s.codeBytes) / (1024.0 * 1024.0),
                        n(s.flushes), static_cast<double>(s.compileNs) / 1e6);
        }
        const brimir::jit::Executor* exec = core.GetSH2JitExecutor(master);
        if (exec != nullptr) {
            const auto& stats = exec->GetStats();
            std::printf("jit %-9s: blocksRun %llu  interpreted %llu  nativeBlocksRun %llu  compileFallbacks %llu  "
                        "staleEntries %llu  chainedBlocks %llu  resumes %llu  runs %llu\n",
                        master ? "master" : "slave", static_cast<unsigned long long>(stats.blocksRun),
                        static_cast<unsigned long long>(stats.interpreted),
                        static_cast<unsigned long long>(stats.nativeBlocksRun),
                        static_cast<unsigned long long>(stats.compileFallbacks),
                        static_cast<unsigned long long>(stats.staleEntries),
                        static_cast<unsigned long long>(stats.chainedBlocks),
                        static_cast<unsigned long long>(stats.resumes),
                        static_cast<unsigned long long>(stats.runs));
            const auto& cache = exec->Cache();
            const uint64_t native = cache.NativeCompiles();
            std::printf("cache %-7s: compiles %llu  nativeCompiles %llu  compileMs %.1f (build %.1f  native %.1f)  "
                        "nativeBytesPerBlock %.0f  peakNativeMB %.1f  staleNativeMB %.1f  invalidations %llu  "
                        "cachedInsts %zu  irEvictions %llu (blocks %llu)  flushes codeCap %llu  requested %llu  "
                        "retiredReuses %llu  retiredEvictions %llu  retiredMB %.1f  dampedBuilds %llu  "
                        "asyncCompiles %llu  asyncDropped %llu  pendingCompiles %zu  irReuses %llu  "
                        "retiredIrInsts %zu  irPoolFreed %llu  irCapMs %.1f\n",
                        master ? "master" : "slave", static_cast<unsigned long long>(cache.Compiles()),
                        static_cast<unsigned long long>(native),
                        (cache.BuildNs() + cache.NativeCompileNs()) / 1e6, cache.BuildNs() / 1e6,
                        cache.NativeCompileNs() / 1e6,
                        native > 0 ? static_cast<double>(cache.NativeBytesCompiled()) / static_cast<double>(native) : 0.0,
                        static_cast<double>(cache.PeakNativeCodeBytes()) / (1024.0 * 1024.0),
                        static_cast<double>(cache.StaleNativeBytes()) / (1024.0 * 1024.0),
                        static_cast<unsigned long long>(cache.Invalidations()),
                        cache.CachedInsts(), static_cast<unsigned long long>(cache.IrEvictions()),
                        static_cast<unsigned long long>(cache.IrEvictedBlocks()),
                        static_cast<unsigned long long>(cache.FlushesCodeCap()),
                        static_cast<unsigned long long>(cache.FlushesRequested()),
                        static_cast<unsigned long long>(cache.RetiredReuses()),
                        static_cast<unsigned long long>(cache.RetiredEvictions()),
                        static_cast<double>(cache.RetiredCodeBytes()) / (1024.0 * 1024.0),
                        static_cast<unsigned long long>(cache.DampedBuilds()),
                        static_cast<unsigned long long>(cache.AsyncCompiles()),
                        static_cast<unsigned long long>(cache.AsyncDropped()), cache.PendingCompiles(),
                        static_cast<unsigned long long>(cache.RetiredIrReuses()), cache.RetiredIrInsts(),
                        static_cast<unsigned long long>(cache.RetiredIrReleases()), cache.IrCapNs() / 1e6);
        }
    }
}

// Both executors' compile counters summed, for per-frame deltas.
struct CompileCounters {
    uint64_t compiles = 0;
    uint64_t nativeCompiles = 0;
    uint64_t compileNs = 0;
    uint64_t flushes = 0;
    uint64_t irEvictions = 0;
    uint64_t reuses = 0;
    uint64_t asyncCompiles = 0;
    uint64_t asyncDropped = 0;
    uint64_t irReuses = 0;
    uint64_t irPoolFreed = 0;
    uint64_t irCapNs = 0;
};

CompileCounters ReadCompileCounters(const brimir::CoreWrapper& core) {
    CompileCounters c;
    for (const bool master : {true, false}) {
        if (const brimir::jit::Executor* exec = core.GetSH2JitExecutor(master); exec != nullptr) {
            const auto& cache = exec->Cache();
            c.compiles += cache.Compiles();
            c.nativeCompiles += cache.NativeCompiles();
            c.compileNs += cache.BuildNs() + cache.NativeCompileNs();
            c.flushes += cache.FlushesCodeCap() + cache.FlushesRequested();
            c.irEvictions += cache.IrEvictions();
            c.reuses += cache.RetiredReuses();
            c.asyncCompiles += cache.AsyncCompiles();
            c.asyncDropped += cache.AsyncDropped();
            c.irReuses += cache.RetiredIrReuses();
            c.irPoolFreed += cache.RetiredIrReleases();
            c.irCapNs += cache.IrCapNs();
        }
    }
    return c;
}

#ifdef BRIMIR_BENCH_TRACE
// --trace-msh2 / --trace-io: a tracer on the master SH-2 in debug tracing mode, writing to the two files.
class TraceSession {
public:
    ~TraceSession() { Close(); }

    // Returns false (message printed) when a file cannot be opened.
    bool Open(brimir::CoreWrapper& core, const Args& args) {
        if (args.traceMsh2.empty() && args.traceIo.empty()) {
            return true;
        }
        ymir::Saturn* saturn = core.GetSaturn();
        if (saturn == nullptr) {
            std::fprintf(stderr, "Tracing needs a loaded core\n");
            return false;
        }
        const auto open = [](const std::string& path, std::FILE*& file) {
            if (path.empty()) {
                return true;
            }
            file = std::fopen(path.c_str(), "wb");
            if (file == nullptr) {
                std::fprintf(stderr, "Cannot open %s for writing\n", path.c_str());
                return false;
            }
            std::setvbuf(file, nullptr, _IOFBF, 1 << 20);
            return true;
        };
        if (!open(args.traceMsh2, m_pcFile) || !open(args.traceIo, m_ioFile)) {
            return false;
        }
        // Cartridge accesses beyond the game's ROM data (MAME's load layout: the image is rounded up to a power of
        // two, MAME's region is not) are traced; no ST-V game: the whole cartridge area
        uint32_t cartROMEnd = 0x0200'0000u;
        uint32_t imageEnd = 0x0200'0000u;
        if (const brimir::stv::GameInfo* game = core.GetSTVGame()) {
            uint32_t dataEnd = 0;
            for (const brimir::stv::RomEntry& rom : game->roms) {
                const uint32_t span = rom.load == brimir::stv::Load::Byte16 ? rom.size * 2 : rom.size;
                dataEnd = std::max(dataEnd, (rom.offset & ~1u) + span);
            }
            cartROMEnd += dataEnd;
        }
        if (auto* cart = dynamic_cast<ymir::cart::STVGameROMCartridge*>(&saturn->SCU.GetCartridge())) {
            imageEnd += static_cast<uint32_t>(cart->GetROMSize());
        }
        std::printf("trace        : cartridge ROM data ends at 0x%08X, image at 0x%08X (I/O trace covers "
                    "0x%08X-0x04FFFFFF)\n",
                    cartROMEnd, imageEnd, cartROMEnd);
        m_first = args.traceMsh2First;
        m_last = args.traceMsh2Last;
        m_tracer = std::make_unique<brimir_tools::SH2TraceWriter>(saturn->masterSH2, m_pcFile, m_ioFile, cartROMEnd);
        m_saturn = saturn;
        saturn->EnableDebugTracing(true);
        saturn->masterSH2.UseTracer(m_tracer.get());
        return true;
    }

    void BeginFrame(int frame) {
        if (m_tracer) {
            m_tracer->SetFrame(frame);
            m_tracer->SetPCTraceEnabled(frame >= m_first && (m_last < 0 || frame <= m_last));
        }
    }

    void Close() {
        if (m_tracer) {
            m_tracer->Flush();
            m_saturn->masterSH2.UseTracer(nullptr);
            m_saturn->EnableDebugTracing(false);
            std::printf("trace        : %llu I/O lines\n", static_cast<unsigned long long>(m_tracer->IOLines()));
            m_tracer.reset();
        }
        for (std::FILE** file : {&m_pcFile, &m_ioFile}) {
            if (*file != nullptr) {
                std::fclose(*file);
                *file = nullptr;
            }
        }
    }

private:
    ymir::Saturn* m_saturn = nullptr;
    std::unique_ptr<brimir_tools::SH2TraceWriter> m_tracer;
    std::FILE* m_pcFile = nullptr;
    std::FILE* m_ioFile = nullptr;
    int m_first = 0;
    int m_last = -1;
};
#else
class TraceSession {
public:
    bool Open(brimir::CoreWrapper&, const Args&) { return true; }
    void BeginFrame(int) {}
    void Close() {}
};
#endif

int Run(const Args& args, const std::filesystem::path& saveDir, const std::filesystem::path& systemDir) {
    if (args.lockstep > 0) {
        brimir::CoreWrapper jitCore;
        brimir::CoreWrapper refCore;
        if (const int rc = LoadContent(jitCore, args, saveDir, systemDir, true, true); rc != 0) {
            return rc;
        }
        if (const int rc = LoadContent(refCore, args, saveDir, systemDir, false, true); rc != 0) {
            return rc;
        }
        if (args.state.empty()) {
            // The virtual RTC would otherwise start at the persisted RTC file's timestamp, which
            // moves between runs. Start both cores at the same fixed date (the Saturn's JP launch)
            // so lockstep runs are reproducible (the core's BRIMIR_RTC_FIXED uses the same date). A save state
            // carries its own RTC time.
            for (brimir::CoreWrapper* core : {&jitCore, &refCore}) {
                if (!brimir::ApplyFixedRtc(*core, brimir::kDeterministicRtcDate)) {
                    std::fprintf(stderr, "Failed to fix the lockstep cores' RTC date\n");
                    return 2;
                }
            }
        }
        // Start the JIT core from the reference core's exact state: some upstream fields are never
        // initialized, so two fresh cores can differ in serialized heap garbage.
        if (!brimir::SyncLockstepCores(refCore, jitCore)) {
            std::fprintf(stderr, "Failed to synchronize the lockstep cores\n");
            return 2;
        }
        constexpr int kChunk = 600;
        const int reload = args.lockstepReload;
        int done = 0;
        int sinceLoad = 0;
        const auto runFrames = [&](int frames) {
            const auto result = brimir::RunLockstep(jitCore, refCore, frames);
            done += result.framesRun;
            sinceLoad += result.framesRun;
            if (!result.divergence.empty()) {
                std::printf("lockstep divergence at frame %d: %s\n", done - 1, result.divergence.c_str());
                return false;
            }
            return true;
        };
        while (done < args.lockstep) {
            int frames = std::min(kChunk, args.lockstep - done);
            if (reload > 0) {
                frames = std::min(frames, reload - sinceLoad);
            }
            if (!runFrames(frames)) {
                return 3;
            }
            if (reload > 0 && sinceLoad == reload && done < args.lockstep) {
                // Rewind both cores by K / 2 frames. The JIT core keeps its compiled blocks, which must
                // be checked against the loaded state's memory before they run.
                auto state = std::make_unique<ymir::savestate::SaveState>();
                refCore.GetSaturn()->SaveState(*state);
                brimir::stv::STVStateBlock stvBlock; // an ST-V game's cabinet: saved and loaded with the state
                const bool isSTV = refCore.CaptureSTVState(stvBlock);
                if (!runFrames(std::min(reload / 2, args.lockstep - done))) {
                    return 3;
                }
                if (done < args.lockstep) {
                    if (!brimir::LoadLockstepState(jitCore, refCore, *state, isSTV ? &stvBlock : nullptr)) {
                        std::fprintf(stderr, "Failed to load the lockstep state\n");
                        return 2;
                    }
                    if (const std::string diff = brimir::CompareCores(jitCore, refCore); !diff.empty()) {
                        std::printf("lockstep divergence after the state load at frame %d: %s\n", done, diff.c_str());
                        return 3;
                    }
                }
                sinceLoad = 0;
            }
            std::printf("lockstep: %d/%d frames identical\n", done, args.lockstep);
            std::fflush(stdout);
        }
        std::printf("lockstep: OK, %d frames identical\n", args.lockstep);
        PrintJitStats(jitCore);
        return 0;
    }

    const auto wallStart = std::chrono::steady_clock::now();
    brimir::CoreWrapper core;
    if (const int rc = LoadContent(core, args, saveDir, systemDir, args.sh2Jit, false); rc != 0) {
        if (!args.sweepSummary.empty()) {
            brimir_tools::SweepSummary failed;
            failed.loadError = g_runInfo.loadError;
            failed.bios = g_runInfo.bios;
            failed.cartridge = g_runInfo.cartridge;
            failed.wallSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - wallStart).count();
            WriteSweepSummary(args, failed);
        }
        return rc;
    }
    if (args.fixedRtc && args.state.empty() && !brimir::ApplyFixedRtc(core, brimir::kDeterministicRtcDate)) {
        std::fprintf(stderr, "Failed to fix the RTC date\n");
        return 2;
    }
    if (args.widescreen) {
        core.SetWidescreenHack(true);
        if (const brimir::WidescreenHack* hack = core.GetWidescreenHack()) {
            std::printf("widescreen: %.*s (%.*s), %s\n", static_cast<int>(hack->title.size()), hack->title.data(),
                        static_cast<int>(hack->region.size()), hack->region.data(),
                        hack->verified ? "tested" : "untested");
        } else {
            std::printf("widescreen: no hack for this disc\n");
        }
    }
    ymir::sh2::VertexTracker* tracker = nullptr;
    const std::unique_ptr<std::FILE, int (*)(std::FILE*)> cornerLog{
        args.cornerLog.empty() ? nullptr : std::fopen(args.cornerLog.c_str(), "wb"), &std::fclose};
    if (args.vertexTracking) {
        if (!core.SetVertexTracking(true)) {
            std::fprintf(stderr, "Not enough memory for --vertex-tracking\n");
            return 2;
        }
        tracker = core.GetSaturn()->GetVertexTracker();
        if (!args.cornerLog.empty() && !cornerLog) {
            std::fprintf(stderr, "Failed to write %s\n", args.cornerLog.c_str());
            return 2;
        }
        tracker->SetCornerLog(cornerLog.get());
    }
    TraceSession trace; // destroyed before core
    if (!trace.Open(core, args)) {
        return 2;
    }
    int framesRun = 0;
    const auto runFrame = [&] {
        const int frame = framesRun++;
        trace.BeginFrame(frame);
        if (!args.inputScript.empty()) {
            core.SetControllerState(0, brimir_tools::JoypadAt(args.inputScript, frame));
        }
        const bool started = core.CheatsMayApply();
        if (tracker != nullptr) {
            tracker->SetLogFrame(static_cast<uint32_t>(frame));
        }
        core.RunFrame();
        if (!started && core.CheatsMayApply()) {
            std::printf("game started after frame %d\n", frame);
        }
    };

    std::vector<int16_t> audioChunk(2048 * 2);
    std::vector<int16_t> frameAudio;
    // Drains the core's audio output (one frame's worth) into frameAudio.
    const auto drainAudio = [&] {
        frameAudio.clear();
        while (const size_t n = core.GetAudioSamples(audioChunk.data(), 2048)) {
            frameAudio.insert(frameAudio.end(), audioChunk.begin(),
                              audioChunk.begin() + static_cast<std::ptrdiff_t>(n * 2));
        }
    };

    // --screenshot-every and --sweep-summary, after every frame (warmup included): false (message printed) when a
    // screenshot cannot be written
    brimir_tools::SweepTracker sweepTracker;
    const auto sweepAfterFrame = [&] {
        const int frame = framesRun - 1;
        const unsigned w = core.GetFramebufferWidth();
        const unsigned h = core.GetFramebufferHeight();
        const void* pixels = core.GetFramebuffer();
        if (!args.sweepSummary.empty()) {
            drainAudio();
            const uint64_t hash =
                pixels != nullptr && w != 0 && h != 0
                    ? brimir_tools::HashFrame(w, h, pixels, core.GetFramebufferPitch())
                    : 0;
            sweepTracker.AddFrame(hash, frameAudio.data(), frameAudio.size() / 2);
        }
        if (args.screenshotEvery > 0 && (frame + 1) % args.screenshotEvery == 0) {
            const std::vector<uint8_t> png = brimir_tools::EncodePng(w, h, pixels, core.GetFramebufferPitch());
            const auto path = std::filesystem::path(args.screenshotDir) / ("f" + std::to_string(frame) + ".png");
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
            if (png.empty() || !out) {
                std::fprintf(stderr, "Failed to write %s\n", path.string().c_str());
                return false;
            }
        }
        return true;
    };

    if (args.dumpAt >= 0) {
        for (int i = 0; i < args.dumpAt; ++i) {
            runFrame();
        }
        trace.Close();
        std::vector<uint8_t> data(core.GetStateSize());
        if (!core.SaveState(data.data(), data.size())) {
            std::fprintf(stderr, "SaveState failed\n");
            return 2;
        }
        std::ofstream out(args.dumpState, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        if (!out) {
            std::fprintf(stderr, "Failed to write %s\n", args.dumpState.c_str());
            return 2;
        }
        std::printf("Wrote save state after %d frames: %s\n", args.dumpAt, args.dumpState.c_str());
        return 0;
    }

    for (int i = 0; i < args.warmup; ++i) {
        runFrame();
        if (!sweepAfterFrame()) {
            return 2;
        }
    }

    core.SetProfilingEnabled(args.profiling);
    core.ResetProfiling();

    std::vector<double> frameMs;
    frameMs.reserve(static_cast<size_t>(args.frames));
    struct FrameHash {
        unsigned w, h;
        uint64_t hash;
    };
    std::vector<FrameHash> frameHashes;
    struct StreamHash {
        int frame;
        size_t size;
        uint64_t hash;
    };
    std::vector<StreamHash> audioHashes;
    std::vector<StreamHash> stateHashes;
    if (args.audioHash) {
        drainAudio(); // the warmup's output is not part of the window
    }
    std::vector<uint8_t> stateData;
    // JIT compile work per measured frame (both CPUs), to explain the slowest frames.
    std::vector<CompileCounters> frameCompiles;
    frameCompiles.reserve(static_cast<size_t>(args.frames));
    const CompileCounters windowStart = ReadCompileCounters(core);
    const auto workerBusyNs = [&core] {
        const brimir::jit::CompileWorker* worker = core.GetSH2JitCompileWorker();
        return worker != nullptr ? worker->BusyNs() : uint64_t{0};
    };
    const uint64_t workerBusyStart = workerBusyNs();
    CompileCounters before = windowStart;
    for (int i = 0; i < args.frames; ++i) {
        const auto start = std::chrono::steady_clock::now();
        runFrame();
        const auto end = std::chrono::steady_clock::now();
        frameMs.push_back(std::chrono::duration<double, std::milli>(end - start).count());
        if (!sweepAfterFrame()) {
            return 2;
        }
        if (args.hash) {
            const unsigned w = core.GetFramebufferWidth();
            const unsigned h = core.GetFramebufferHeight();
            frameHashes.push_back(
                {w, h, brimir_tools::HashFrame(w, h, core.GetFramebuffer(), core.GetFramebufferPitch())});
        }
        if (args.audioHash) {
            if (args.sweepSummary.empty()) { // else sweepAfterFrame drained this frame's audio
                drainAudio();
            }
            const size_t samples = frameAudio.size() / 2;
            audioHashes.push_back({i, samples, brimir_tools::HashAudio(frameAudio.data(), samples)});
        }
        if (args.saveStateEvery > 0 && (i + 1) % args.saveStateEvery == 0) {
            stateData.assign(core.GetStateSize(), 0);
            if (!core.SaveState(stateData.data(), stateData.size())) {
                std::fprintf(stderr, "SaveState failed after measured frame %d\n", i);
                return 2;
            }
            if (args.saveStateDir != "-") {
                const auto path = std::filesystem::path(args.saveStateDir) / ("frame_" + std::to_string(i) + ".state");
                std::ofstream out(path, std::ios::binary | std::ios::trunc);
                out.write(reinterpret_cast<const char*>(stateData.data()), static_cast<std::streamsize>(stateData.size()));
                if (!out) {
                    std::fprintf(stderr, "Failed to write %s\n", path.string().c_str());
                    return 2;
                }
            }
            stateHashes.push_back({i, stateData.size(), brimir_tools::HashBytes(stateData.data(), stateData.size())});
        }
        const CompileCounters after = ReadCompileCounters(core);
        frameCompiles.push_back({after.compiles - before.compiles, after.nativeCompiles - before.nativeCompiles,
                                 after.compileNs - before.compileNs, after.flushes - before.flushes,
                                 after.irEvictions - before.irEvictions});
        before = after;
        // Cache occupancy over long runs: IR-only instructions (IR cap) and native code held.
        if (args.sh2Jit && (i + 1) % 1800 == 0) {
            for (const bool master : {true, false}) {
                if (const brimir::jit::Executor* exec = core.GetSH2JitExecutor(master); exec != nullptr) {
                    const auto& cache = exec->Cache();
                    std::printf("jit progress : frame %d  %-6s  blocks %zu  cachedInsts %zu  irEvictions %llu  "
                                "nativeCompiles %llu\n",
                                args.warmup + i + 1, master ? "master" : "slave", cache.Size(), cache.CachedInsts(),
                                static_cast<unsigned long long>(cache.IrEvictions()),
                                static_cast<unsigned long long>(cache.NativeCompiles()));
                }
            }
        }
    }
    trace.Close();

    if (!args.sweepSummary.empty()) {
        brimir_tools::SweepSummary summary;
        summary.stats = sweepTracker.Stats();
        if (const ymir::Saturn* saturn = core.GetSaturn(); saturn != nullptr) {
            summary.hasPC = true;
            summary.masterPC = saturn->masterSH2.GetProbe().PC();
            summary.slavePC = saturn->slaveSH2.GetProbe().PC();
        }
        summary.wallSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - wallStart).count();
        summary.bios = g_runInfo.bios;
        summary.cartridge = g_runInfo.cartridge;
        summary.cartridgeMessage = g_runInfo.cartridgeMessage;
        if (!WriteSweepSummary(args, summary)) {
            return 2;
        }
    }

    for (size_t i = 0; i < frameHashes.size(); ++i) {
        std::printf("frame %zu %ux%u %016llx\n", i, frameHashes[i].w, frameHashes[i].h,
                    static_cast<unsigned long long>(frameHashes[i].hash));
    }
    for (const StreamHash& a : audioHashes) {
        std::printf("audio %d %zu %016llx\n", a.frame, a.size, static_cast<unsigned long long>(a.hash));
    }
    for (const StreamHash& s : stateHashes) {
        std::printf("state %d %zu %016llx\n", s.frame, s.size, static_cast<unsigned long long>(s.hash));
    }

    double total = 0.0;
    for (double ms : frameMs) {
        total += ms;
    }
    const double avg = total / static_cast<double>(frameMs.size());

    const brimir::Profiler& profiler = core.GetProfiler();
    const double ymirMs = AvgMs(profiler, "Ymir_RunFrame");
    const double masterMs = AvgMs(profiler, "SH2_Master");
    const double slaveMs = AvgMs(profiler, "SH2_Slave");
    const auto share = [ymirMs](double ms) { return ymirMs > 0.0 ? 100.0 * ms / ymirMs : 0.0; };

    std::printf("content      : %s\n", args.game.empty() ? "(BIOS menu)" : args.game.c_str());
    std::printf("frames       : %d (warmup %d)\n", args.frames, args.warmup);
    std::printf("sh2 jit      : %s\n", args.sh2Jit ? "on" : "off");
    if (!args.game.empty()) {
        std::printf("cd preload   : %s\n", args.cdPreload ? "on" : "off");
    }
    std::printf("threaded VDP : %s\n", args.threadedVdp ? "on" : "off");
    std::printf("threaded SCSP: %s\n", args.threadedScsp ? "on" : "off");
    if (core.IsSH2CacheEmulationActive()) {
        std::printf("sh2 cache    : on\n");
    }
    if (tracker != nullptr) {
        std::printf("vertex track : on\n");
    }
    if (cornerLog) {
        const auto known = static_cast<unsigned long long>(tracker->GetLoggedKnownCorners());
        const auto total = static_cast<unsigned long long>(tracker->GetLoggedCorners());
        std::printf("corners      : %llu of %llu recovered (%.2f%%)\n", known, total,
                    total != 0 ? 100.0 * static_cast<double>(known) / static_cast<double>(total) : 0.0);
    }
    // Frames over one 60 Hz frame time (16.7 ms): the stutter count.
    const long long over167 = static_cast<long long>(
        std::count_if(frameMs.begin(), frameMs.end(), [](double ms) { return ms > 16.7; }));
    std::printf("ms/frame     : avg %.3f  p50 %.3f  p95 %.3f  p99 %.3f  max %.3f  over16.7 %lld\n", avg,
                Percentile(frameMs, 0.50), Percentile(frameMs, 0.95), Percentile(frameMs, 0.99),
                *std::max_element(frameMs.begin(), frameMs.end()), over167);
    std::printf("fps (host)   : %.1f\n", avg > 0.0 ? 1000.0 / avg : 0.0);
    std::printf("Ymir_RunFrame: %.3f ms/frame\n", ymirMs);
    std::printf("SH2 master   : %.3f ms/frame (%.1f%% of Ymir_RunFrame)\n", masterMs, share(masterMs));
    std::printf("SH2 slave    : %.3f ms/frame (%.1f%% of Ymir_RunFrame)\n", slaveMs, share(slaveMs));
    std::printf("SH2 total    : %.3f ms/frame (%.1f%% of Ymir_RunFrame)\n", masterMs + slaveMs,
                share(masterMs + slaveMs));
    if (args.sh2Jit) {
        PrintJitStats(core); // totals since initialization (warmup included)
        const CompileCounters& w = before;
        const auto peakMB = [&core](bool master) {
            const brimir::jit::Executor* exec = core.GetSH2JitExecutor(master);
            return exec != nullptr ? static_cast<double>(exec->Cache().PeakNativeCodeBytes()) / (1024.0 * 1024.0) : 0.0;
        };
        std::printf("jit window   : compiles %llu  nativeCompiles %llu  compileMs %.1f  flushes %llu  irEvictions %llu  "
                    "reuses %llu  peakNativeMB master %.1f slave %.1f  framesCompiling %lld  "
                    "workerMs %.3f/frame  async %llu  dropped %llu  irReuses %llu  irPoolFreed %llu  irCapMs %.1f\n",
                    static_cast<unsigned long long>(w.compiles - windowStart.compiles),
                    static_cast<unsigned long long>(w.nativeCompiles - windowStart.nativeCompiles),
                    (w.compileNs - windowStart.compileNs) / 1e6,
                    static_cast<unsigned long long>(w.flushes - windowStart.flushes),
                    static_cast<unsigned long long>(w.irEvictions - windowStart.irEvictions),
                    static_cast<unsigned long long>(w.reuses - windowStart.reuses), peakMB(true),
                    peakMB(false),
                    static_cast<long long>(std::count_if(frameCompiles.begin(), frameCompiles.end(),
                                                         [](const CompileCounters& c) { return c.compiles > 0; })),
                    static_cast<double>(workerBusyNs() - workerBusyStart) / 1e6 / static_cast<double>(args.frames),
                    static_cast<unsigned long long>(w.asyncCompiles - windowStart.asyncCompiles),
                    static_cast<unsigned long long>(w.asyncDropped - windowStart.asyncDropped),
                    static_cast<unsigned long long>(w.irReuses - windowStart.irReuses),
                    static_cast<unsigned long long>(w.irPoolFreed - windowStart.irPoolFreed),
                    (w.irCapNs - windowStart.irCapNs) / 1e6);
        std::vector<size_t> order(frameMs.size());
        for (size_t i = 0; i < order.size(); ++i) {
            order[i] = i;
        }
        const size_t shown = std::min<size_t>(5, order.size());
        std::partial_sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(shown), order.end(),
                          [&](size_t a, size_t b) { return frameMs[a] > frameMs[b]; });
        for (size_t k = 0; k < shown; ++k) {
            const size_t i = order[k];
            const CompileCounters& c = frameCompiles[i];
            std::printf("slow frame   : %zu  %.3f ms  compiles %llu  nativeCompiles %llu  compileMs %.3f  flushes %llu  irEvictions %llu\n",
                        static_cast<size_t>(args.warmup) + i, frameMs[i], static_cast<unsigned long long>(c.compiles),
                        static_cast<unsigned long long>(c.nativeCompiles), c.compileNs / 1e6,
                        static_cast<unsigned long long>(c.flushes), static_cast<unsigned long long>(c.irEvictions));
        }
    }
    return 0;
}

} // namespace
