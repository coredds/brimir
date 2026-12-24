// Brimir - brimir_vkhost: headless libretro host
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0

#include "compare.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace vkhost {

namespace {

namespace fs = std::filesystem;

fs::path SelfPath() {
#ifdef _WIN32
    char buffer[MAX_PATH * 4];
    const DWORD n = GetModuleFileNameA(nullptr, buffer, static_cast<DWORD>(sizeof(buffer)));
    if (n > 0 && n < sizeof(buffer)) {
        return fs::path(std::string(buffer, n));
    }
#elif defined(__APPLE__)
    char buffer[4096];
    uint32_t size = sizeof(buffer);
    if (_NSGetExecutablePath(buffer, &size) == 0) {
        std::error_code ec;
        const fs::path exe = fs::canonical(buffer, ec);
        return ec ? fs::path(buffer) : exe;
    }
#else
    std::error_code ec;
    const fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    if (!ec) {
        return exe;
    }
#endif
    return {};
}

std::string Quote(const std::string& text) {
#ifdef _WIN32
    return "\"" + text + "\"";
#else
    std::string out = "'";
    for (const char c : text) {
        if (c == '\'') {
            out += "'\\''";
        } else {
            out += c;
        }
    }
    return out + "'";
#endif
}

unsigned long ProcessId() {
#ifdef _WIN32
    return GetCurrentProcessId();
#else
    return static_cast<unsigned long>(getpid());
#endif
}

struct ChildResult {
    int exitCode = -1;
    double seconds = 0;
    std::vector<std::string> hashLines; // "frame <i> <w>x<h> <hash>"
    fs::path stderrFile;
};

std::string ReadAll(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// Runs this executable once. A system directory is copied first, because the core rewrites the RTC file in it.
ChildResult RunChild(const fs::path& self, const std::vector<std::string>& args, const std::string& systemDir,
                     const fs::path& workDir, const std::string& tag) {
    ChildResult result;
    std::vector<std::string> full = args;
    fs::path sysCopy;
    if (!systemDir.empty()) {
        sysCopy = workDir / ("system-" + tag);
        std::error_code ec;
        fs::remove_all(sysCopy, ec);
        fs::copy(systemDir, sysCopy, fs::copy_options::recursive, ec);
        if (ec) {
            std::fprintf(stderr, "compare: cannot copy the system directory: %s\n", ec.message().c_str());
            return result;
        }
        full.push_back("--system-dir");
        full.push_back(sysCopy.string());
    }
    const fs::path outFile = workDir / ("stdout-" + tag + ".txt");
    result.stderrFile = workDir / ("stderr-" + tag + ".txt");

    std::string command = Quote(self.string());
    for (const std::string& arg : full) {
        command += " " + Quote(arg);
    }
    command += " > " + Quote(outFile.string()) + " 2> " + Quote(result.stderrFile.string());
#ifdef _WIN32
    command = "\"" + command + "\""; // cmd /c strips one pair of outer quotes
#endif
    const auto start = std::chrono::steady_clock::now();
    const int status = std::system(command.c_str());
    result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
#ifdef _WIN32
    result.exitCode = status;
#else
    result.exitCode = (status != -1 && WIFEXITED(status)) ? WEXITSTATUS(status) : -1;
#endif
    if (!sysCopy.empty()) {
        std::error_code ec;
        fs::remove_all(sysCopy, ec);
    }

    std::istringstream lines(ReadAll(outFile));
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.rfind("frame ", 0) == 0) {
            result.hashLines.push_back(line);
        }
    }
    return result;
}

// The lines of a child's stderr that say how the run went (its own summary and any check failure).
void PrintSummary(const char* label, const ChildResult& child) {
    std::istringstream lines(ReadAll(child.stderrFile));
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.rfind("vkhost: ", 0) == 0) {
            std::printf("compare: %s: %s\n", label, line.c_str() + 8);
        } else if (line.find("Vulkan VDP1 renderer active") != std::string::npos ||
                   line.find("VDP1 on the GPU") != std::string::npos ||
                   line.find("VDP1 upscaling") != std::string::npos) {
            std::printf("compare: %s: %s\n", label, line.c_str());
        }
    }
}

struct Ppm {
    uint32_t w = 0;
    uint32_t h = 0;
    std::vector<uint8_t> rgb;
};

bool ReadPpm(const fs::path& path, Ppm& out) {
    std::ifstream in(path, std::ios::binary);
    std::string magic;
    unsigned w = 0;
    unsigned h = 0;
    unsigned maxval = 0;
    in >> magic >> w >> h >> maxval;
    if (!in || magic != "P6" || maxval != 255 || w == 0 || h == 0) {
        return false;
    }
    in.get(); // the single whitespace after the header
    out.w = w;
    out.h = h;
    out.rgb.resize(static_cast<size_t>(w) * h * 3);
    in.read(reinterpret_cast<char*>(out.rgb.data()), static_cast<std::streamsize>(out.rgb.size()));
    return static_cast<bool>(in);
}

// Removes the work directory when it goes out of scope unless the logs and dumps are worth keeping.
class WorkDir {
public:
    explicit WorkDir(fs::path path) : m_path(std::move(path)) {}
    ~WorkDir() {
        if (!m_keep) {
            std::error_code ec;
            fs::remove_all(m_path, ec);
        }
    }
    WorkDir(const WorkDir&) = delete;
    WorkDir& operator=(const WorkDir&) = delete;
    const fs::path& Path() const { return m_path; }
    void Keep() { m_keep = true; }

private:
    fs::path m_path;
    bool m_keep = false;
};

// The last lines of a child's stderr, for a run that failed before it produced anything to compare.
void PrintTail(const char* label, const ChildResult& child) {
    std::vector<std::string> all;
    std::istringstream lines(ReadAll(child.stderrFile));
    std::string line;
    while (std::getline(lines, line)) {
        all.push_back(line);
    }
    const size_t from = all.size() > 12 ? all.size() - 12 : 0;
    for (size_t i = from; i < all.size(); ++i) {
        std::fprintf(stderr, "compare: %s stderr: %s\n", label, all[i].c_str());
    }
}

// --compare-state: diffs each pair of states the children saved (brimir_state_diff: the VDP1 framebuffers strictly, the
// renderer section up to its allowlist). Reports every differing pair, prints the first one's diff and copies both of
// its states into <dumpRoot>/states. Returns the number of identical pairs.
size_t CompareStates(const fs::path& self, const CompareConfig& config, const fs::path& refStates,
                     const fs::path& vkStates, const fs::path& work, const fs::path& dumpRoot,
                     const std::function<void(const std::string&)>& fail) {
#ifdef _WIN32
    const fs::path stateDiff = self.parent_path() / "brimir_state_diff.exe";
#else
    const fs::path stateDiff = self.parent_path() / "brimir_state_diff";
#endif
    std::error_code ec;
    if (!fs::exists(stateDiff, ec)) {
        fail("--compare-state: brimir_state_diff not found next to this executable (" + stateDiff.string() + ")");
        return 0;
    }
    const int expected = config.frames / config.stateEvery;
    const std::string gpuName = CompareApiName(config.api);
    const std::string refName = CompareReferenceName(config.reference);
    size_t identical = 0;
    size_t differing = 0;
    int first = -1;
    // The other sections, informational (brimir_state_diff's first line): the most differing bytes over the pairs.
    size_t otherMax[5] = {};
    for (int k = 0; k < expected; ++k) {
        char name[32];
        std::snprintf(name, sizeof(name), "state_%05d.bin", (k + 1) * config.stateEvery - 1);
        const fs::path a = refStates / name;
        const fs::path b = vkStates / name;
        if (!fs::exists(a, ec) || !fs::exists(b, ec)) {
            fail(std::string("--compare-state: missing state ") + name + " (" + refName + " " +
                 (fs::exists(a, ec) ? "saved" : "missing") + ", " + gpuName + " " + (fs::exists(b, ec) ? "saved" : "missing") +
                 ")");
            break;
        }
        const fs::path out = work / "state-diff.txt";
        std::string command = Quote(stateDiff.string()) + (config.strictStates ? " --strict " : " ") +
                              Quote(a.string()) + " " + Quote(b.string()) + " > " + Quote(out.string()) + " 2>&1";
#ifdef _WIN32
        command = "\"" + command + "\"";
#endif
        const int status = std::system(command.c_str());
#ifdef _WIN32
        const int code = status;
#else
        const int code = (status != -1 && WIFEXITED(status)) ? WEXITSTATUS(status) : -1;
#endif
        const std::string text = ReadAll(out);
        size_t other[5] = {};
        const size_t pos = text.find("  system ");
        if (pos != std::string::npos &&
            std::sscanf(text.c_str() + pos, "  system %zu, msh2 %zu, ssh2 %zu, scsp %zu, vdp (without renderer) %zu",
                        &other[0], &other[1], &other[2], &other[3], &other[4]) == 5) {
            for (int i = 0; i < 5; ++i) {
                otherMax[i] = std::max(otherMax[i], other[i]);
            }
        }
        if (code == 0) {
            ++identical;
            continue;
        }
        ++differing;
        if (first < 0) {
            first = (k + 1) * config.stateEvery - 1;
            std::printf("compare: FAILED: the states after recorded frame %d differ (brimir_state_diff exit %d):\n", first,
                        code);
            std::istringstream lines(text);
            std::string line;
            while (std::getline(lines, line)) {
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                std::printf("compare:   %s\n", line.c_str());
            }
            const fs::path dir = dumpRoot / "states";
            fs::create_directories(dir, ec);
            fs::copy_file(a, dir / (std::string(name) + "." + refName), fs::copy_options::overwrite_existing, ec);
            fs::copy_file(b, dir / (std::string(name) + "." + gpuName), fs::copy_options::overwrite_existing, ec);
            std::printf("compare:   states copied to %s\n", dir.string().c_str());
        }
    }
    std::printf("compare: states: %zu of %d pairs identical (every %d recorded frames%s); other sections "
                "(%s), most differing bytes: system %zu, msh2 %zu, ssh2 %zu, scsp %zu, vdp %zu\n",
                identical, expected, config.stateEvery, config.strictStates ? ", strict: every section" : "",
                config.strictStates ? "compared" : "informational", otherMax[0], otherMax[1], otherMax[2], otherMax[3],
                otherMax[4]);
    if (differing > 0) {
        fail(std::to_string(differing) + " of " + std::to_string(expected) + " state pairs differ, first after frame " +
             std::to_string(first));
    }
    return identical;
}

} // namespace

int RunCompare(const CompareConfig& config) {
    const fs::path self = SelfPath();
    if (self.empty()) {
        std::fprintf(stderr, "compare: cannot find this executable\n");
        return 2;
    }
    const fs::path workPath = fs::temp_directory_path() / "brimir_vkhost" /
                              ("compare-" + std::to_string(ProcessId()) + "-" +
                               std::to_string(static_cast<long long>(
                                   std::chrono::steady_clock::now().time_since_epoch().count())));
    std::error_code ec;
    fs::create_directories(workPath, ec);
    if (ec) {
        std::fprintf(stderr, "compare: cannot create %s: %s\n", workPath.string().c_str(), ec.message().c_str());
        return 2;
    }
    WorkDir workGuard(workPath);
    const fs::path& work = workGuard.Path();
    const fs::path dumpRoot = config.dumpDir.empty() ? work / "dump" : fs::path(config.dumpDir);

    // The GPU child: "vulkan" / "opengl" in the messages (the Vulkan ones as they always were).
    const std::string gpuName = CompareApiName(config.api);
    const bool vulkan = config.api == CompareApi::Vulkan;
    const std::string gpuTag = vulkan ? "vk" : "gl";
    // The reference child: "software", or "vulkan" with --compare opengl-vulkan (then it runs first, as software does).
    const std::string refName = CompareReferenceName(config.reference);
    const bool vulkanReference = config.reference == CompareReference::Vulkan;
    const std::string refTag = vulkanReference ? "vk" : "sw";

    std::vector<std::string> swArgs = BuildChildArgs(config.args, false, config.api, config.reference);
    std::vector<std::string> gpuArgs = BuildChildArgs(config.args, true, config.api, config.reference);
    for (const auto& [key, value] : config.vulkanOptions) {
        gpuArgs.push_back("--option");
        gpuArgs.push_back(key + "=" + value);
    }
    // Test hook (tests/vkhost_checks.cmake, tests/gl_checks.cmake): extra arguments for the Vulkan child (the GPU child
    // or a Vulkan reference) or the OpenGL child only, so the "the GPU run really used the compute output" checks below
    // can be exercised with --refuse-hw, --fake-api and the like.
    const auto addHookArgs = [](std::vector<std::string>& args, const char* variable) {
        if (const char* extra = std::getenv(variable)) {
            std::istringstream words(extra);
            std::string word;
            while (words >> word) {
                args.push_back(word);
            }
        }
    };
    addHookArgs(gpuArgs, vulkan ? "BRIMIR_VKHOST_COMPARE_VULKAN_ARGS" : "BRIMIR_VKHOST_COMPARE_OPENGL_ARGS");
    if (vulkanReference) {
        addHookArgs(swArgs, "BRIMIR_VKHOST_COMPARE_VULKAN_ARGS");
    }
    const std::vector<std::string> frameArgs = {"--frames", std::to_string(config.frames), "--hash"};
    swArgs.insert(swArgs.end(), frameArgs.begin(), frameArgs.end());
    gpuArgs.insert(gpuArgs.end(), frameArgs.begin(), frameArgs.end());
    const fs::path swStates = work / ("states-" + refTag);
    const fs::path gpuStates = work / ("states-" + gpuTag);
    if (config.stateEvery > 0) {
        swArgs.insert(swArgs.end(), {"--save-state-every", std::to_string(config.stateEvery), swStates.string()});
        gpuArgs.insert(gpuArgs.end(), {"--save-state-every", std::to_string(config.stateEvery), gpuStates.string()});
    }

    std::printf("compare: %s run (%d frames)...\n", refName.c_str(), config.frames);
    std::fflush(stdout);
    const ChildResult sw = RunChild(self, swArgs, config.systemDir, work, refTag);
    PrintSummary(refName.c_str(), sw);
    std::printf("compare: %s: exit %d, %zu frames, %.1f s\n", refName.c_str(), sw.exitCode, sw.hashLines.size(),
                sw.seconds);
    if (vulkanReference && sw.exitCode == 4) {
        std::fprintf(stderr, "compare: no usable Vulkan device\n");
        return 4;
    }
    // A Vulkan reference whose own checks failed (exit 3) is still compared, as the GPU child is, and fails below
    if (sw.exitCode != 0 && !(vulkanReference && sw.exitCode == 3)) {
        std::fprintf(stderr, "compare: the %s run failed\n", refName.c_str());
        PrintTail(refName.c_str(), sw);
        return 2;
    }

    std::printf("compare: %s run...\n", gpuName.c_str());
    std::fflush(stdout);
    const ChildResult gpu = RunChild(self, gpuArgs, config.systemDir, work, gpuTag);
    PrintSummary(gpuName.c_str(), gpu);
    std::printf("compare: %s: exit %d, %zu frames, %.1f s\n", gpuName.c_str(), gpu.exitCode, gpu.hashLines.size(),
                gpu.seconds);
    if (gpu.exitCode == 4) {
        std::fprintf(stderr, vulkan ? "compare: no usable Vulkan device\n" : "compare: no usable OpenGL context\n");
        return 4;
    }
    if (gpu.exitCode != 0 && gpu.exitCode != 3) {
        std::fprintf(stderr, "compare: the %s run failed\n", gpuName.c_str());
        PrintTail(gpuName.c_str(), gpu);
        return 2;
    }

    const size_t common = std::min(sw.hashLines.size(), gpu.hashLines.size());
    size_t differing = 0;
    size_t first = common;
    for (size_t i = 0; i < common; ++i) {
        if (sw.hashLines[i] != gpu.hashLines[i]) {
            if (first == common) {
                first = i;
            }
            ++differing;
        }
    }
    const size_t expected = static_cast<size_t>(config.frames);
    bool failed = false;
    auto fail = [&](const std::string& message) {
        failed = true;
        std::printf("compare: FAILED: %s\n", message.c_str());
    };
    if (sw.exitCode != 0) {
        fail("the " + refName + " run's own checks failed (exit 3)");
    }
    if (gpu.exitCode != 0) {
        fail("the " + gpuName + " run's own checks failed (exit 3)");
    }
    if (sw.hashLines.size() != gpu.hashLines.size()) {
        fail("frame counts differ: " + refName + " " + std::to_string(sw.hashLines.size()) + ", " + gpuName + " " +
             std::to_string(gpu.hashLines.size()));
    }
    if (sw.hashLines.size() != expected || gpu.hashLines.size() != expected) {
        fail("expected " + std::to_string(expected) + " frames from each run, got " + refName + " " +
             std::to_string(sw.hashLines.size()) + ", " + gpuName + " " + std::to_string(gpu.hashLines.size()));
    }

    // The GPU run must have used the compute output for every frame, at the internal resolution asked for, or the
    // comparison proves nothing; so must a Vulkan reference, or the OpenGL run would only have been compared with
    // software.
    const GpuFacts facts = ParseGpuFacts(ReadAll(gpu.stderrFile), config.api);
    for (const std::string& failure :
         GpuFactsFailures(facts, config.api, static_cast<long long>(expected), config.expectedScale)) {
        fail(failure);
    }
    GpuFacts refFacts;
    if (vulkanReference) {
        refFacts = ParseGpuFacts(ReadAll(sw.stderrFile), CompareApi::Vulkan);
        for (const std::string& failure :
             GpuFactsFailures(refFacts, CompareApi::Vulkan, static_cast<long long>(expected), config.expectedScale)) {
            fail(failure);
        }
    }

    if (differing > 0) {
        failed = true;
        std::printf("compare: FAILED: %zu of %zu frames differ, first at frame %zu\n", differing, common, first);
        std::printf("compare:   %-8s: %s\n", refName.c_str(), sw.hashLines[first].c_str());
        std::printf("compare:   %-8s: %s\n", gpuName.c_str(), gpu.hashLines[first].c_str());

        // Run both again up to that frame and dump just it.
        const fs::path swDump = dumpRoot / refName;
        const fs::path gpuDump = dumpRoot / gpuName;
        fs::create_directories(swDump, ec);
        fs::create_directories(gpuDump, ec);
        const std::string frameCount = std::to_string(first + 1);
        auto rerun = [&](bool gpuChild, const fs::path& dir, const std::string& tag) {
            std::vector<std::string> args = BuildChildArgs(config.args, gpuChild, config.api, config.reference);
            if (gpuChild) {
                for (const auto& [key, value] : config.vulkanOptions) {
                    args.push_back("--option");
                    args.push_back(key + "=" + value);
                }
            }
            for (const std::string& a : {std::string("--frames"), frameCount, std::string("--hash"),
                                         std::string("--dump-dir"), dir.string(), std::string("--dump-frame"),
                                         std::to_string(first)}) {
                args.push_back(a);
            }
            return RunChild(self, args, config.systemDir, work, tag);
        };
        const ChildResult swAgain = rerun(false, swDump, refTag + "-dump");
        const ChildResult gpuAgain = rerun(true, gpuDump, gpuTag + "-dump");
        const bool reproduced = swAgain.hashLines.size() == first + 1 && gpuAgain.hashLines.size() == first + 1 &&
                                swAgain.hashLines[first] == sw.hashLines[first] &&
                                gpuAgain.hashLines[first] == gpu.hashLines[first];
        if (!reproduced) {
            std::printf("compare:   note: the re-run did not reproduce the same frame hashes (non-deterministic?)\n");
        }

        char name[32];
        std::snprintf(name, sizeof(name), "frame_%05zu.ppm", first);
        Ppm a;
        Ppm b;
        const bool haveA = ReadPpm(swDump / name, a);
        const bool haveB = ReadPpm(gpuDump / name, b);
        if (!haveA || !haveB) {
            std::printf("compare:   could not read the dumped frames in %s\n", dumpRoot.string().c_str());
        } else {
            std::printf("compare:   frame %zu: %s %ux%u, %s %ux%u; dumps: %s, %s\n", first, refName.c_str(), a.w, a.h,
                        gpuName.c_str(), b.w, b.h, (swDump / name).string().c_str(), (gpuDump / name).string().c_str());
            if (a.w == b.w && a.h == b.h) {
                size_t pixels = 0;
                bool reported = false;
                for (uint32_t y = 0; y < a.h; ++y) {
                    for (uint32_t x = 0; x < a.w; ++x) {
                        const size_t o = (static_cast<size_t>(y) * a.w + x) * 3;
                        if (!std::equal(a.rgb.begin() + o, a.rgb.begin() + o + 3, b.rgb.begin() + o)) {
                            ++pixels;
                            if (!reported) {
                                reported = true;
                                std::printf("compare:   first differing pixel (%u,%u): %s 0x%02X%02X%02X, "
                                            "%s 0x%02X%02X%02X\n",
                                            x, y, refName.c_str(), a.rgb[o], a.rgb[o + 1], a.rgb[o + 2],
                                            gpuName.c_str(), b.rgb[o], b.rgb[o + 1], b.rgb[o + 2]);
                            }
                        }
                    }
                }
                if (pixels == 0) {
                    std::printf("compare:   the RGB pixels are identical (the hash covers the X byte too)\n");
                } else {
                    std::printf("compare:   %zu of %zu pixels differ\n", pixels, static_cast<size_t>(a.w) * a.h);
                }
            }
        }
    }

    size_t statePairs = 0;
    if (config.stateEvery > 0) {
        statePairs = CompareStates(self, config, swStates, gpuStates, work, dumpRoot, fail);
    }

    if (failed) {
        workGuard.Keep();
        std::printf("compare: FAILED (work directory kept: %s)\n", work.string().c_str());
        return 3;
    }
    if (vulkan) {
        std::printf("compare: OK, %zu frames identical (software vs vulkan VDP2 renderer: %lld hardware frames, "
                    "%lld core submits, validation %s, %lld validation errors)\n",
                    common, facts.hardwareFrames, facts.work, facts.checksOn ? "on" : "off", facts.checkErrors);
    } else if (vulkanReference) {
        std::printf("compare: OK, %zu frames identical (vulkan vs opengl VDP2 renderer: %lld hardware frames, "
                    "%lld core GL calls, debug output %s, %lld debug-output errors; vulkan VDP2 renderer: %lld "
                    "hardware frames, %lld core submits, validation %s, %lld validation errors)\n",
                    common, facts.hardwareFrames, facts.work, facts.checksOn ? "on" : "off", facts.checkErrors,
                    refFacts.hardwareFrames, refFacts.work, refFacts.checksOn ? "on" : "off", refFacts.checkErrors);
    } else {
        std::printf("compare: OK, %zu frames identical (software vs opengl VDP2 renderer: %lld hardware frames, "
                    "%lld core GL calls, debug output %s, %lld debug-output errors)\n",
                    common, facts.hardwareFrames, facts.work, facts.checksOn ? "on" : "off", facts.checkErrors);
    }
    if (config.stateEvery > 0) {
        std::printf("compare: OK, %zu state pairs identical (every %d frames)\n", statePairs, config.stateEvery);
    }
    return 0;
}

} // namespace vkhost
