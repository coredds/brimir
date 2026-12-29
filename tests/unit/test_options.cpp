// Brimir - Core options metadata tests
// Validates that options.cpp exposes the expected keys and defaults.

#include "catch_amalgamated.hpp"
#include "options.hpp"
#include <brimir/core_wrapper.hpp>
#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

TEST_CASE("Core options include profiling option", "[options][libretro]") {
    const struct retro_core_options_v2* options = brimir_get_core_options_v2();
    REQUIRE(options != nullptr);
    REQUIRE(options->definitions != nullptr);

    const retro_core_option_v2_definition* found = nullptr;
    for (int i = 0; options->definitions[i].key != nullptr; ++i) {
        if (std::strcmp(options->definitions[i].key, "brimir_profiling") == 0) {
            found = &options->definitions[i];
            break;
        }
    }

    REQUIRE(found != nullptr);
    REQUIRE(found->default_value != nullptr);
    REQUIRE(std::strcmp(found->default_value, "disabled") == 0);
}

TEST_CASE("Core options include the RTC mode option", "[options][libretro][rtc]") {
    const struct retro_core_options_v2* options = brimir_get_core_options_v2();
    REQUIRE(options != nullptr);

    const retro_core_option_v2_definition* found = nullptr;
    for (int i = 0; options->definitions[i].key != nullptr; ++i) {
        if (std::strcmp(options->definitions[i].key, "brimir_rtc_mode") == 0) {
            found = &options->definitions[i];
            break;
        }
    }

    REQUIRE(found != nullptr);
    CHECK(std::strcmp(found->desc, "RTC Mode") == 0);
    REQUIRE(found->category_key != nullptr);
    CHECK(std::strcmp(found->category_key, "system") == 0);
    REQUIRE(found->default_value != nullptr);
    CHECK(std::strcmp(found->default_value, "virtual") == 0);
    REQUIRE(found->values[0].value != nullptr);
    REQUIRE(found->values[1].value != nullptr);
    CHECK(std::strcmp(found->values[0].value, "virtual") == 0);
    CHECK(std::strcmp(found->values[1].value, "host") == 0);
    CHECK(found->values[2].value == nullptr);
    REQUIRE(found->info != nullptr);
    CHECK(std::strstr(found->info, "Applies when content is loaded") != nullptr);
}

TEST_CASE("Core options: Screen Rotation is Auto by default and keeps the explicit values", "[options][libretro][stv]") {
    const struct retro_core_options_v2* options = brimir_get_core_options_v2();
    REQUIRE(options != nullptr);

    const retro_core_option_v2_definition* found = nullptr;
    for (int i = 0; options->definitions[i].key != nullptr; ++i) {
        if (std::strcmp(options->definitions[i].key, "brimir_rotation") == 0) {
            found = &options->definitions[i];
            break;
        }
    }

    REQUIRE(found != nullptr);
    REQUIRE(found->default_value != nullptr);
    CHECK(std::strcmp(found->default_value, "auto") == 0);
    const struct {
        const char* value;
        const char* label;
    } expected[] = {{"auto", "Auto"}, {"0", "None"}, {"90", "90\u00B0"}, {"180", "180\u00B0"}, {"270", "270\u00B0"}};
    int i = 0;
    for (const auto& e : expected) {
        INFO("value " << i);
        REQUIRE(found->values[i].value != nullptr);
        CHECK(std::strcmp(found->values[i].value, e.value) == 0);
        REQUIRE(found->values[i].label != nullptr);
        CHECK(std::strcmp(found->values[i].label, e.label) == 0);
        ++i;
    }
    CHECK(found->values[i].value == nullptr);
    REQUIRE(found->info != nullptr);
    CHECK(std::strstr(found->info, "Auto") != nullptr);
}

TEST_CASE("cartridge: core option values and labels", "[options][libretro][cartridge]") {
    const struct retro_core_options_v2* options = brimir_get_core_options_v2();
    REQUIRE(options != nullptr);

    const retro_core_option_v2_definition* found = nullptr;
    for (int i = 0; options->definitions[i].key != nullptr; ++i) {
        if (std::strcmp(options->definitions[i].key, "brimir_cartridge") == 0) {
            found = &options->definitions[i];
            break;
        }
    }

    REQUIRE(found != nullptr);
    CHECK(std::strcmp(found->desc, "Cartridge") == 0);
    REQUIRE(found->category_key != nullptr);
    CHECK(std::strcmp(found->category_key, "system") == 0);
    REQUIRE(found->default_value != nullptr);
    CHECK(std::strcmp(found->default_value, "auto") == 0);
    REQUIRE(found->info != nullptr);
    CHECK(std::strstr(found->info, "Applies when content is loaded") != nullptr);
    CHECK(std::strstr(found->info, "mpr-18811-mx.ic1") != nullptr);
    CHECK(std::strstr(found->info, "mpr-19367-mx.ic1") != nullptr);

    using brimir::CartridgeChoice;
    const struct {
        const char* value;
        CartridgeChoice choice;
    } expected[] = {
        { "auto", CartridgeChoice::Auto },
        { "none", CartridgeChoice::None },
        { "dram_1mb", CartridgeChoice::DRAM8Mbit },
        { "dram_4mb", CartridgeChoice::DRAM32Mbit },
        { "backup", CartridgeChoice::Backup },
        { "rom_kof95", CartridgeChoice::ROM_KOF95 },
        { "rom_ultraman", CartridgeChoice::ROM_Ultraman },
    };
    size_t i = 0;
    for (const auto& e : expected) {
        CAPTURE(e.value);
        REQUIRE(found->values[i].value != nullptr);
        CHECK(std::strcmp(found->values[i].value, e.value) == 0);
        CHECK(found->values[i].label != nullptr);
        CHECK(brimir_cartridge_choice(e.value) == e.choice);
        ++i;
    }
    CHECK(found->values[i].value == nullptr);
    CHECK(brimir_cartridge_choice(nullptr) == CartridgeChoice::Auto);
    CHECK(brimir_cartridge_choice("bogus") == CartridgeChoice::Auto);
}

TEST_CASE("peripherals: gun crosshair option values", "[options][libretro][peripherals]") {
    const struct retro_core_options_v2* options = brimir_get_core_options_v2();
    REQUIRE(options != nullptr);
    const retro_core_option_v2_definition* found = nullptr;
    for (int i = 0; options->definitions[i].key != nullptr; ++i) {
        if (std::strcmp(options->definitions[i].key, "brimir_gun_crosshair") == 0) {
            found = &options->definitions[i];
            break;
        }
    }
    REQUIRE(found != nullptr);
    CHECK(std::strcmp(found->desc, "Gun Crosshair") == 0);
    REQUIRE(found->category_key != nullptr);
    CHECK(std::strcmp(found->category_key, "input") == 0);
    bool categoryExists = false;
    for (int i = 0; options->categories[i].key != nullptr; ++i) {
        categoryExists = categoryExists || std::strcmp(options->categories[i].key, "input") == 0;
    }
    CHECK(categoryExists);
    CHECK(std::strcmp(found->default_value, "cross") == 0);
    const char* const values[] = {"cross", "dot", "off"};
    for (int i = 0; i < 3; ++i) {
        REQUIRE(found->values[i].value != nullptr);
        CHECK(std::strcmp(found->values[i].value, values[i]) == 0);
    }
    CHECK(found->values[3].value == nullptr);
}

TEST_CASE("controllers: deadzone and mouse sensitivity option values and labels", "[options][libretro][peripherals]") {
    const struct retro_core_options_v2* options = brimir_get_core_options_v2();
    REQUIRE(options != nullptr);
    const auto find = [&](const char* key) -> const retro_core_option_v2_definition* {
        for (int i = 0; options->definitions[i].key != nullptr; ++i) {
            if (std::strcmp(options->definitions[i].key, key) == 0) {
                return &options->definitions[i];
            }
        }
        return nullptr;
    };
    const struct {
        const char* key;
        const char* desc;
        const char* defaultValue;
        int first;
        int last;
    } expected[] = {
        { "brimir_analog_deadzone", "Analog Stick Deadzone", "15", 0, 30 },
        { "brimir_trigger_deadzone", "Trigger Deadzone", "15", 0, 30 },
        { "brimir_mouse_sensitivity", "Mouse Sensitivity", "100", 5, 200 },
    };
    for (const auto& e : expected) {
        CAPTURE(e.key);
        const auto* found = find(e.key);
        REQUIRE(found != nullptr);
        CHECK(std::strcmp(found->desc, e.desc) == 0);
        REQUIRE(found->category_key != nullptr);
        CHECK(std::strcmp(found->category_key, "input") == 0);
        REQUIRE(found->default_value != nullptr);
        CHECK(std::strcmp(found->default_value, e.defaultValue) == 0);
        REQUIRE(found->info != nullptr);
        CHECK(std::strstr(found->info, "Applies immediately") != nullptr);
        size_t i = 0;
        for (int percent = e.first; percent <= e.last; percent += 5, ++i) {
            CAPTURE(percent);
            REQUIRE(found->values[i].value != nullptr);
            CHECK(std::to_string(percent) == found->values[i].value);
            REQUIRE(found->values[i].label != nullptr);
            CHECK(std::to_string(percent) + "%" == found->values[i].label);
        }
        CHECK(found->values[i].value == nullptr);
    }
    // The option values as settings (the libretro layer's parse)
    const brimir::InputSettings settings = brimir_input_settings("0", "30", "5");
    CHECK(settings.analogDeadzone == 0);
    CHECK(settings.triggerDeadzone == 30);
    CHECK(settings.mouseSensitivity == 5);
    // Out-of-range or unknown values fall back to the option defaults
    const brimir::InputSettings fallback = brimir_input_settings("31", "bogus", "201");
    CHECK(fallback.analogDeadzone == 15);
    CHECK(fallback.triggerDeadzone == 15);
    CHECK(fallback.mouseSensitivity == 100);
    const brimir::InputSettings none = brimir_input_settings(nullptr, nullptr, nullptr);
    CHECK(none.analogDeadzone == 15);
    CHECK(none.mouseSensitivity == 100);
}

TEST_CASE("widescreen: Widescreen Hack and Aspect Ratio options", "[options][libretro][widescreen]") {
    const struct retro_core_options_v2* options = brimir_get_core_options_v2();
    REQUIRE(options != nullptr);
    const auto find = [&](const char* key) -> const retro_core_option_v2_definition* {
        for (int i = 0; options->definitions[i].key != nullptr; ++i) {
            if (std::strcmp(options->definitions[i].key, key) == 0) {
                return &options->definitions[i];
            }
        }
        return nullptr;
    };
    const auto values = [](const retro_core_option_v2_definition* option) {
        std::vector<std::string> out;
        for (int i = 0; option->values[i].value != nullptr; ++i) {
            out.emplace_back(option->values[i].value);
        }
        return out;
    };

    const auto* hack = find("brimir_widescreen_hack");
    REQUIRE(hack != nullptr);
    CHECK(std::strcmp(hack->desc, "Widescreen Hack") == 0);
    CHECK(std::strcmp(hack->category_key, "video") == 0);
    CHECK(std::strcmp(hack->default_value, "disabled") == 0);
    CHECK(values(hack) == std::vector<std::string>{"disabled", "enabled"});
    REQUIRE(hack->info != nullptr);
    CHECK(std::strstr(hack->info, "SegaXtreme") != nullptr);

    const auto* aspect = find("brimir_aspect_ratio");
    REQUIRE(aspect != nullptr);
    CHECK(std::strcmp(aspect->desc, "Aspect Ratio") == 0);
    CHECK(std::strcmp(aspect->category_key, "video") == 0);
    CHECK(std::strcmp(aspect->default_value, "auto") == 0);
    CHECK(values(aspect) == std::vector<std::string>{"auto", "4:3", "16:9"});

    using Mode = brimir::CoreWrapper::AspectRatioMode;
    CHECK(brimir_aspect_ratio_mode("auto") == Mode::Auto);
    CHECK(brimir_aspect_ratio_mode("4:3") == Mode::Standard);
    CHECK(brimir_aspect_ratio_mode("16:9") == Mode::Wide);
    CHECK(brimir_aspect_ratio_mode("bogus") == Mode::Auto);
    CHECK(brimir_aspect_ratio_mode(nullptr) == Mode::Auto);
}

TEST_CASE("accuracy: core option values and labels", "[options][libretro][accuracy]") {
    const struct retro_core_options_v2* options = brimir_get_core_options_v2();
    REQUIRE(options != nullptr);
    const auto find = [&](const char* key) -> const retro_core_option_v2_definition* {
        for (int i = 0; options->definitions[i].key != nullptr; ++i) {
            if (std::strcmp(options->definitions[i].key, key) == 0) {
                return &options->definitions[i];
            }
        }
        return nullptr;
    };
    struct Expected {
        const char* key;
        const char* desc;
        const char* category;
        const char* defaultValue;
        std::vector<const char*> values;
        const char* applies;
    };
    const Expected expected[] = {
        { "brimir_sh2_overclock", "SH-2 CPU Clock", "system", "100",
          { "50", "60", "70", "80", "90", "100", "125", "150", "175", "200", "250", "300" },
          "Applies immediately" },
        { "brimir_sh2_cache", "SH-2 Cache Emulation", "system", "disabled", { "disabled", "enabled" },
          "Applies when content is loaded" },
        { "brimir_cdblock_lle", "CD Block Low-Level Emulation", "media", "disabled", { "disabled", "enabled" },
          "Applies when content is loaded" },
        { "brimir_scsp_granularity", "SCSP Step Granularity", "audio", "0", { "0", "1", "2", "3", "4", "5" },
          "Applies immediately" },
        { "brimir_threaded_scsp", "Threaded Sound (SCSP)", "audio", "disabled", { "disabled", "enabled" },
          "Applies immediately" },
    };
    for (const auto& e : expected) {
        CAPTURE(e.key);
        const auto* found = find(e.key);
        REQUIRE(found != nullptr);
        CHECK(std::strcmp(found->desc, e.desc) == 0);
        REQUIRE(found->category_key != nullptr);
        CHECK(std::strcmp(found->category_key, e.category) == 0);
        REQUIRE(found->default_value != nullptr);
        CHECK(std::strcmp(found->default_value, e.defaultValue) == 0);
        REQUIRE(found->info != nullptr);
        CHECK(std::strstr(found->info, e.applies) != nullptr);
        size_t i = 0;
        for (const char* value : e.values) {
            REQUIRE(found->values[i].value != nullptr);
            CHECK(std::strcmp(found->values[i].value, value) == 0);
            CHECK(found->values[i].label != nullptr);
            ++i;
        }
        CHECK(found->values[i].value == nullptr);
    }
    const auto* lle = find("brimir_cdblock_lle");
    REQUIRE(lle != nullptr);
    for (const char* name : brimir::CoreWrapper::kCDBlockROMFileNames) {
        CHECK(std::strstr(lle->info, name) != nullptr);
    }
}

TEST_CASE("Core options default values match OptionCache defaults", "[options][libretro]") {
    const struct retro_core_options_v2* options = brimir_get_core_options_v2();
    REQUIRE(options != nullptr);
    REQUIRE(options->definitions != nullptr);

    struct Expected {
        const char* key;
        const char* default_value;
    };

    Expected expected[] = {
        { "brimir_bios",                 "auto"     },
        { "brimir_deinterlacing",        "enabled"  },
        { "brimir_deinterlace_mode",     "bob"      },
        { "brimir_autodetect_region",    "enabled"  },
        { "brimir_audio_interpolation",  "linear"   },
        { "brimir_audio_volume",         "100"      },
        { "brimir_rotation",             "auto"     },
        { "brimir_widescreen_hack",      "disabled" },
        { "brimir_aspect_ratio",         "auto"     },
        { "brimir_overscan",             "0"        },
        { "brimir_cd_speed",             "2"        },
        { "brimir_sh2_overclock",        "100"      },
        { "brimir_sh2_jit",              "disabled" },
        { "brimir_sh2_jit_compile_thread", "auto"   },
        { "brimir_profiling",            "disabled" },
        { "brimir_rtc_mode",             "virtual"  },
        { "brimir_cartridge",            "auto"     },
        { "brimir_gun_crosshair",        "cross"    },
        { "brimir_analog_deadzone",      "15"       },
        { "brimir_trigger_deadzone",     "15"       },
        { "brimir_mouse_sensitivity",    "100"      },
        { "brimir_sh2_cache",            "disabled" },
        { "brimir_cdblock_lle",          "disabled" },
        { "brimir_scsp_granularity",     "0"        },
        { "brimir_threaded_scsp",        "disabled" },
#ifdef BRIMIR_GPU_RENDERER
        { "brimir_renderer",             "software" },
        { "brimir_internal_resolution",  "1"        },
        { "brimir_vdp1_upscaling",       "enabled"  },
        { "brimir_vdp1_crack_fill",      "disabled" },
#endif
    };

    for (const auto& e : expected) {
        const retro_core_option_v2_definition* found = nullptr;
        for (int i = 0; options->definitions[i].key != nullptr; ++i) {
            if (std::strcmp(options->definitions[i].key, e.key) == 0) {
                found = &options->definitions[i];
                break;
            }
        }

        INFO("Looking for option: " << e.key);
        REQUIRE(found != nullptr);
        REQUIRE(found->default_value != nullptr);
        INFO("Default for " << e.key << ": expected '" << e.default_value << "', got '" << found->default_value << "'");
        REQUIRE(std::strcmp(found->default_value, e.default_value) == 0);
    }
}

namespace {

const char* const kModes[] = { "bob", "weave", "blend", "current", "none" };

bool ExpectedEffective(bool deinterlacingOn, const char* mode) {
    return deinterlacingOn && std::strcmp(mode, "none") != 0;
}

const char* DeinterlacingValue(bool on) {
    return on ? "enabled" : "disabled";
}

// Applies one option set the way apply_core_options does and returns the flag last written to the core.
struct FakeCoreFlag {
    BrimirDeinterlaceOptions cache;
    bool flag = true; // CoreWrapper::Initialize turns deinterlacing on
    int writes = 0;

    void Apply(const char* deinterlacing, const char* mode, bool force) {
        bool effective = true;
        if (brimir_update_deinterlace(cache, deinterlacing, mode, force, effective)) {
            flag = effective;
            ++writes;
        }
    }
};

} // namespace

TEST_CASE("Deinterlacing effective flag is Deinterlacing ON and mode not None", "[options][libretro]") {
    for (bool on : {false, true}) {
        for (const char* mode : kModes) {
            INFO("deinterlacing " << DeinterlacingValue(on) << ", mode " << mode);
            CHECK(brimir_deinterlace_effective(DeinterlacingValue(on), mode) == ExpectedEffective(on, mode));
        }
    }
}

TEST_CASE("Deinterlacing options at load give the same flag for every combination", "[options][libretro]") {
    for (bool on : {false, true}) {
        for (const char* mode : kModes) {
            INFO("deinterlacing " << DeinterlacingValue(on) << ", mode " << mode);
            FakeCoreFlag core;
            core.Apply(DeinterlacingValue(on), mode, true);
            CHECK(core.flag == ExpectedEffective(on, mode));
        }
    }
}

TEST_CASE("Deinterlacing options live change of either option, in either order", "[options][libretro]") {
    for (bool startOn : {false, true}) {
        for (const char* startMode : kModes) {
            for (bool endOn : {false, true}) {
                for (const char* endMode : kModes) {
                    for (bool deinterlacingFirst : {false, true}) {
                        INFO("from " << DeinterlacingValue(startOn) << "/" << startMode << " to "
                                     << DeinterlacingValue(endOn) << "/" << endMode
                                     << (deinterlacingFirst ? ", Deinterlacing changed first" : ", mode changed first"));
                        FakeCoreFlag core;
                        core.Apply(DeinterlacingValue(startOn), startMode, true);
                        REQUIRE(core.flag == ExpectedEffective(startOn, startMode));

                        // Frontend applies each change on a frame of its own.
                        if (deinterlacingFirst) {
                            core.Apply(DeinterlacingValue(endOn), startMode, false);
                            core.Apply(DeinterlacingValue(endOn), endMode, false);
                        } else {
                            core.Apply(DeinterlacingValue(startOn), endMode, false);
                            core.Apply(DeinterlacingValue(endOn), endMode, false);
                        }
                        CHECK(core.flag == ExpectedEffective(endOn, endMode));

                        // Both changes in the same poll give the same result.
                        FakeCoreFlag together;
                        together.Apply(DeinterlacingValue(startOn), startMode, true);
                        together.Apply(DeinterlacingValue(endOn), endMode, false);
                        CHECK(together.flag == ExpectedEffective(endOn, endMode));
                    }
                }
            }
        }
    }
}

TEST_CASE("Deinterlacing off is not undone by the mode option", "[options][libretro]") {
    FakeCoreFlag core;
    core.Apply("disabled", "bob", true);
    CHECK_FALSE(core.flag);
    core.Apply("disabled", "weave", false);
    CHECK_FALSE(core.flag);
    core.Apply("enabled", "weave", false);
    CHECK(core.flag);
    core.Apply("enabled", "none", false);
    CHECK_FALSE(core.flag);
}

TEST_CASE("Deinterlacing options write the core only on a change or when forced", "[options][libretro]") {
    FakeCoreFlag core;
    core.Apply("enabled", "bob", false);
    CHECK(core.writes == 0);
    core.Apply("enabled", "bob", true);
    CHECK(core.writes == 1);
    core.Apply("disabled", "bob", false);
    CHECK(core.writes == 2);
    core.Apply("disabled", "bob", false);
    CHECK(core.writes == 2);
}

TEST_CASE("Deinterlacing options keep the cached value when the frontend returns none", "[options][libretro]") {
    FakeCoreFlag core;
    core.Apply("disabled", "none", true);
    core.Apply(nullptr, nullptr, false);
    CHECK(core.cache.deinterlacing == "disabled");
    CHECK(core.cache.mode == "none");
    CHECK_FALSE(core.flag);
}

TEST_CASE("Deinterlacing option cache defaults match the option definitions", "[options][libretro]") {
    const struct retro_core_options_v2* options = brimir_get_core_options_v2();
    BrimirDeinterlaceOptions cache;
    for (int i = 0; options->definitions[i].key != nullptr; ++i) {
        if (std::strcmp(options->definitions[i].key, "brimir_deinterlacing") == 0) {
            CHECK(cache.deinterlacing == options->definitions[i].default_value);
        }
        if (std::strcmp(options->definitions[i].key, "brimir_deinterlace_mode") == 0) {
            CHECK(cache.mode == options->definitions[i].default_value);
        }
    }
}
#ifdef BRIMIR_GPU_RENDERER
namespace {

const retro_core_option_v2_definition* FindOption(const char* key) {
    const struct retro_core_options_v2* options = brimir_get_core_options_v2();
    REQUIRE(options != nullptr);
    for (int i = 0; options->definitions[i].key != nullptr; ++i) {
        if (std::strcmp(options->definitions[i].key, key) == 0) {
            return &options->definitions[i];
        }
    }
    return nullptr;
}

} // namespace

TEST_CASE("Core options include the renderer option with the built APIs (GPU renderer builds)", "[options][libretro]") {
    const retro_core_option_v2_definition* found = FindOption("brimir_renderer");
    REQUIRE(found != nullptr);
    CHECK(std::strcmp(found->desc, "Renderer (restart required)") == 0);
    REQUIRE(found->category_key != nullptr);
    CHECK(std::strcmp(found->category_key, "video") == 0);
    REQUIRE(found->default_value != nullptr);
    CHECK(std::strcmp(found->default_value, "software") == 0);

    // Software first, then each API this build has: Vulkan, OpenGL
    std::vector<std::pair<const char*, const char*>> expected = {{"software", "Software"}};
#ifdef BRIMIR_VULKAN
    expected.emplace_back("vulkan", "Vulkan");
#endif
#ifdef BRIMIR_OPENGL
    expected.emplace_back("opengl", "OpenGL");
#endif
    for (size_t i = 0; i < expected.size(); ++i) {
        INFO("value " << i);
        REQUIRE(found->values[i].value != nullptr);
        REQUIRE(found->values[i].label != nullptr);
        CHECK(std::strcmp(found->values[i].value, expected[i].first) == 0);
        CHECK(std::strcmp(found->values[i].label, expected[i].second) == 0);
    }
    CHECK(found->values[expected.size()].value == nullptr);

    REQUIRE(found->info != nullptr);
    CHECK(std::strstr(found->info, "Software draws every frame on the CPU") != nullptr);
    // A video driver that does not match the selected API runs the software renderer
    CHECK(std::strstr(found->info, "never switches video drivers") != nullptr);
    CHECK(std::strstr(found->info, "software renderer") != nullptr);
    CHECK(std::strstr(found->info, "Applies when content is loaded") != nullptr);
}

#ifdef BRIMIR_OPENGL
TEST_CASE("The renderer text says what OpenGL needs and draws (OpenGL builds)", "[options][libretro]") {
    const retro_core_option_v2_definition* found = FindOption("brimir_renderer");
    REQUIRE(found != nullptr);
    REQUIRE(found->info != nullptr);
    CHECK(std::strstr(found->info, "OpenGL draws VDP1 (polygons and sprites) and VDP2 (backgrounds) on the GPU") !=
          nullptr);
    CHECK(std::strstr(found->info, "on the CPU, at 1x") == nullptr);
    // Internal resolution applies on OpenGL (plan 4a)
    CHECK(std::strstr(found->info, "OpenGL draws VDP1 (polygons and sprites) and VDP2 (backgrounds) on the GPU and "
                                   "enables Internal Resolution. Needs RetroArch's glcore video driver") != nullptr);
    CHECK(std::strstr(found->info, "for now") == nullptr);
    CHECK(std::strstr(found->info, "RetroArch's glcore video driver") != nullptr);
    // The core asks for its context on RetroArch's gl driver too (GET_PREFERRED_HW_RENDER answering OPENGL)
    CHECK(std::strstr(found->info, "(the gl driver is accepted too)") != nullptr);
    CHECK(std::strstr(found->info, "OpenGL 4.3") != nullptr);
    // Software frames through the blit need OpenGL 3.3 (draw-only); below it no frame is presented. Whether a frontend
    // gives an older context to a core asking for 4.3 is its driver's choice: the text says what happens if it does.
    CHECK(std::strstr(found->info,
                      "(if the driver gives the core OpenGL 3.3 to 4.2, it shows software frames)") != nullptr);
    CHECK(std::strstr(found->info, "OpenGL 3.3 to 4.2 get") == nullptr);
}
#else
TEST_CASE("The renderer option has no OpenGL value without OpenGL", "[options][libretro]") {
    const retro_core_option_v2_definition* found = FindOption("brimir_renderer");
    REQUIRE(found != nullptr);
    for (int i = 0; found->values[i].value != nullptr; ++i) {
        CHECK(std::strcmp(found->values[i].value, "opengl") != 0);
    }
    REQUIRE(found->info != nullptr);
    CHECK(std::strstr(found->info, "OpenGL") == nullptr);
    // The Vulkan-only text, whole: the OpenGL sentences leave it alone
    CHECK(std::string(found->info) ==
          "Software draws every frame on the CPU. Vulkan draws VDP1 (polygons and sprites) and VDP2 (backgrounds) on "
          "the GPU and enables Internal Resolution. Needs the frontend's vulkan video driver and a Vulkan 1.2 GPU (older "
          "ones get software frames through a plain copy). The core never switches video drivers: with a driver that "
          "does not match, it runs the software renderer. Applies when content is loaded.");
}
#endif
#else
TEST_CASE("Core options have no renderer option without a GPU renderer", "[options][libretro]") {
    const struct retro_core_options_v2* options = brimir_get_core_options_v2();
    REQUIRE(options != nullptr);
    for (int i = 0; options->definitions[i].key != nullptr; ++i) {
        CHECK(std::strcmp(options->definitions[i].key, "brimir_renderer") != 0);
    }
}
#endif

#ifdef BRIMIR_GPU_RENDERER
TEST_CASE("Core options include the internal resolution option (GPU renderer builds)", "[options][libretro]") {
    const struct retro_core_options_v2* options = brimir_get_core_options_v2();
    REQUIRE(options != nullptr);

    const retro_core_option_v2_definition* found = nullptr;
    for (int i = 0; options->definitions[i].key != nullptr; ++i) {
        if (std::strcmp(options->definitions[i].key, "brimir_internal_resolution") == 0) {
            found = &options->definitions[i];
            break;
        }
    }

    REQUIRE(found != nullptr);
    // Both GPU renderers use it (D12): the label names neither
    CHECK(std::strcmp(found->desc, "Internal Resolution") == 0);
    REQUIRE(found->info != nullptr);
    REQUIRE(found->category_key != nullptr);
    CHECK(std::strcmp(found->category_key, "video") == 0);
    REQUIRE(found->default_value != nullptr);
    CHECK(std::strcmp(found->default_value, "1") == 0);
#if defined(__ANDROID__)
    // Android: up to 2x, and the text says that it froze a phone and what to do then
    const char* const values[] = {"1", "2"};
    const char* const labels[] = {"1x (Native)", "2x"};
    constexpr int count = 2;
    CHECK(std::strstr(found->info, "3x") == nullptr);
    CHECK(std::strstr(found->info, "2x is new on Android") != nullptr);
    CHECK(std::strstr(found->info, "Galaxy A56") != nullptr);
    CHECK(std::strstr(found->info, "go back to 1x") != nullptr);
#else
    const char* const values[] = {"1", "2", "3", "4"};
    const char* const labels[] = {"1x (Native)", "2x", "3x", "4x"};
    constexpr int count = 4;
    CHECK(std::strstr(found->info, "Android") == nullptr);
#endif
    for (int i = 0; i < count; ++i) {
        INFO("value " << i);
        REQUIRE(found->values[i].value != nullptr);
        REQUIRE(found->values[i].label != nullptr);
        CHECK(std::strcmp(found->values[i].value, values[i]) == 0);
        CHECK(std::strcmp(found->values[i].label, labels[i]) == 0);
    }
    CHECK(found->values[count].value == nullptr);
}

#endif

TEST_CASE("The internal resolution that applies is capped at 2x on Android", "[options][libretro]") {
    unsigned requested = 0;
    // Android: any value above 2x (an old option file, an override, a netplay host's value) applies as 2x
    CHECK(brimir_internal_resolution_scale("1", true, &requested) == 1);
    CHECK(requested == 1);
    CHECK(brimir_internal_resolution_scale("2", true, &requested) == 2);
    CHECK(requested == 2);
    CHECK(brimir_internal_resolution_scale("3", true, &requested) == 2);
    CHECK(requested == 3);
    CHECK(brimir_internal_resolution_scale("4", true, &requested) == 2);
    CHECK(requested == 4);
    CHECK(brimir_internal_resolution_scale("9", true, &requested) == 2);
    CHECK(requested == 4);
    CHECK(brimir_internal_resolution_scale("junk", true, &requested) == 1);
    CHECK(requested == 1);
    CHECK(brimir_internal_resolution_scale(nullptr, true) == 1);
    // Elsewhere: the value, 1-4 (an unknown or out of range value clamps as before)
    CHECK(brimir_internal_resolution_scale("1", false, &requested) == 1);
    CHECK(brimir_internal_resolution_scale("2", false, &requested) == 2);
    CHECK(requested == 2);
    CHECK(brimir_internal_resolution_scale("3", false) == 3);
    CHECK(brimir_internal_resolution_scale("4", false) == 4);
    CHECK(brimir_internal_resolution_scale("9", false) == 4);
    CHECK(brimir_internal_resolution_scale("0", false) == 1);
    CHECK(brimir_internal_resolution_scale("junk", false) == 1);
    CHECK(brimir_internal_resolution_scale(nullptr, false) == 1);
    // This build: what the core passes
    CHECK(brimir_internal_resolution_scale("3", kBrimirAndroid) == (kBrimirAndroid ? 2u : 3u));
}

TEST_CASE("The internal resolution cap log line says what was capped and why", "[options][libretro]") {
    const std::string note = brimir_internal_resolution_cap_note(3);
    CHECK(note.find("3x") != std::string::npos);
    CHECK(note.find("not available on Android") != std::string::npos);
    CHECK(note.find("using 2x") != std::string::npos);
    CHECK(brimir_internal_resolution_cap_note(4).find("4x") != std::string::npos);
}

#ifdef BRIMIR_GPU_RENDERER
TEST_CASE("Core options include the VDP1 upscaling option (GPU renderer builds)", "[options][libretro]") {
    const struct retro_core_options_v2* options = brimir_get_core_options_v2();
    REQUIRE(options != nullptr);

    const retro_core_option_v2_definition* found = nullptr;
    for (int i = 0; options->definitions[i].key != nullptr; ++i) {
        if (std::strcmp(options->definitions[i].key, "brimir_vdp1_upscaling") == 0) {
            found = &options->definitions[i];
            break;
        }
    }

    REQUIRE(found != nullptr);
    CHECK(std::strcmp(found->desc, "VDP1 Upscaling") == 0);
    REQUIRE(found->info != nullptr);
    CHECK(std::strstr(found->info, "polygons and sprites (VDP1) at the internal resolution") != nullptr);
    CHECK(std::strstr(found->info, "artefacts") != nullptr);
    REQUIRE(found->category_key != nullptr);
    CHECK(std::strcmp(found->category_key, "video") == 0);
    REQUIRE(found->default_value != nullptr);
    CHECK(std::strcmp(found->default_value, "enabled") == 0);
    const char* const values[] = {"enabled", "disabled"};
    const char* const labels[] = {"Enabled", "Disabled"};
    for (int i = 0; i < 2; ++i) {
        INFO("value " << i);
        REQUIRE(found->values[i].value != nullptr);
        REQUIRE(found->values[i].label != nullptr);
        CHECK(std::strcmp(found->values[i].value, values[i]) == 0);
        CHECK(std::strcmp(found->values[i].label, labels[i]) == 0);
    }
    CHECK(found->values[2].value == nullptr);
}

TEST_CASE("Core options include the VDP1 crack fill option, off by default (GPU renderer builds)",
          "[options][libretro]") {
    const struct retro_core_options_v2* options = brimir_get_core_options_v2();
    REQUIRE(options != nullptr);
    const retro_core_option_v2_definition* found = nullptr;
    for (int i = 0; options->definitions[i].key != nullptr; ++i) {
        if (std::strcmp(options->definitions[i].key, "brimir_vdp1_crack_fill") == 0) {
            found = &options->definitions[i];
            // Below the option it depends on
            REQUIRE(i > 0);
            CHECK(std::strcmp(options->definitions[i - 1].key, "brimir_vdp1_upscaling") == 0);
            break;
        }
    }
    REQUIRE(found != nullptr);
    CHECK(std::strcmp(found->desc, "VDP1 Crack Fill (Experimental)") == 0);
    REQUIRE(found->info != nullptr);
    CHECK(std::strstr(found->info, "Only used with VDP1 Upscaling at Internal Resolution 2x or more.") != nullptr);
    CHECK(std::strstr(found->info, "Applies immediately.") != nullptr);
    REQUIRE(found->category_key != nullptr);
    CHECK(std::strcmp(found->category_key, "video") == 0);
    REQUIRE(found->default_value != nullptr);
    CHECK(std::strcmp(found->default_value, "disabled") == 0);
    REQUIRE(found->values[0].value != nullptr);
    CHECK(std::strcmp(found->values[0].value, "disabled") == 0);
    REQUIRE(found->values[1].value != nullptr);
    CHECK(std::strcmp(found->values[1].value, "enabled") == 0);
    CHECK(found->values[2].value == nullptr);
}

TEST_CASE("The VDP1 crack fill and exact corners options are experimental and off by default (GPU renderer builds)",
          "[options][libretro]") {
    for (const char* key : {"brimir_vdp1_crack_fill", "brimir_vdp1_exact_corners"}) {
        INFO(key);
        const retro_core_option_v2_definition* option = FindOption(key);
        REQUIRE(option != nullptr);
        REQUIRE(option->desc != nullptr);
        CHECK(std::strstr(option->desc, "(Experimental") != nullptr);
        REQUIRE(option->info != nullptr);
        CHECK(std::strncmp(option->info, "Experimental. ", 14) == 0);
        REQUIRE(option->default_value != nullptr);
        CHECK(std::strcmp(option->default_value, "disabled") == 0);
    }
}

// The GPU option texts name only the renderers this build has (plan 4c decision 1)
#if defined(BRIMIR_VULKAN) && defined(BRIMIR_OPENGL)
TEST_CASE("The GPU option texts name Vulkan and OpenGL (builds with both)", "[options][libretro]") {
    const retro_core_option_v2_definition* resolution = FindOption("brimir_internal_resolution");
    const retro_core_option_v2_definition* upscaling = FindOption("brimir_vdp1_upscaling");
    REQUIRE(resolution != nullptr);
    REQUIRE(upscaling != nullptr);
    REQUIRE(resolution->info != nullptr);
    REQUIRE(upscaling->info != nullptr);
    CHECK(std::strstr(resolution->info, "Renderer = Vulkan or OpenGL") != nullptr);
    CHECK(std::strstr(resolution->info, "Used by the GPU renderers (Renderer = Vulkan or OpenGL); ignored by the "
                                        "software renderer and by the copy-only and draw-only outputs.") != nullptr);
    CHECK(std::strstr(upscaling->info, "Only used with Renderer = Vulkan or OpenGL at Internal Resolution 2x or "
                                       "more.") != nullptr);
}
#elif defined(BRIMIR_VULKAN)
TEST_CASE("The GPU option texts name only Vulkan (Vulkan-only builds: Android)", "[options][libretro]") {
    const retro_core_option_v2_definition* renderer = FindOption("brimir_renderer");
    const retro_core_option_v2_definition* resolution = FindOption("brimir_internal_resolution");
    const retro_core_option_v2_definition* upscaling = FindOption("brimir_vdp1_upscaling");
    REQUIRE(renderer != nullptr);
    REQUIRE(resolution != nullptr);
    REQUIRE(upscaling != nullptr);
    REQUIRE(renderer->info != nullptr);
    REQUIRE(resolution->info != nullptr);
    REQUIRE(upscaling->info != nullptr);
    CHECK(std::strstr(resolution->info, "Used by the Vulkan renderer (Renderer = Vulkan); ignored by the software "
                                        "renderer and by the copy-only output.") != nullptr);
    CHECK(std::strstr(upscaling->info, "Only used with Renderer = Vulkan at Internal Resolution 2x or more.") !=
          nullptr);
    for (const retro_core_option_v2_definition* option : {renderer, resolution, upscaling}) {
        INFO(option->key);
        CHECK(std::strstr(option->info, "OpenGL") == nullptr);
        CHECK(std::strstr(option->info, "draw-only") == nullptr);
    }
}
#elif defined(BRIMIR_OPENGL)
TEST_CASE("The GPU option texts name only OpenGL (OpenGL-only builds)", "[options][libretro]") {
    const retro_core_option_v2_definition* renderer = FindOption("brimir_renderer");
    const retro_core_option_v2_definition* resolution = FindOption("brimir_internal_resolution");
    const retro_core_option_v2_definition* upscaling = FindOption("brimir_vdp1_upscaling");
    REQUIRE(renderer != nullptr);
    REQUIRE(resolution != nullptr);
    REQUIRE(upscaling != nullptr);
    REQUIRE(renderer->info != nullptr);
    REQUIRE(resolution->info != nullptr);
    REQUIRE(upscaling->info != nullptr);
    CHECK(std::strstr(resolution->info, "Used by the OpenGL renderer (Renderer = OpenGL); ignored by the software "
                                        "renderer and by the draw-only output.") != nullptr);
    CHECK(std::strstr(upscaling->info, "Only used with Renderer = OpenGL at Internal Resolution 2x or more.") !=
          nullptr);
    for (const retro_core_option_v2_definition* option : {renderer, resolution, upscaling}) {
        INFO(option->key);
        CHECK(std::strstr(option->info, "Vulkan") == nullptr);
        CHECK(std::strstr(option->info, "copy-only") == nullptr);
    }
}
#endif
#else
TEST_CASE("Core options have no internal resolution option without a GPU renderer", "[options][libretro]") {
    const struct retro_core_options_v2* options = brimir_get_core_options_v2();
    REQUIRE(options != nullptr);
    for (int i = 0; options->definitions[i].key != nullptr; ++i) {
        CHECK(std::strcmp(options->definitions[i].key, "brimir_internal_resolution") != 0);
        CHECK(std::strcmp(options->definitions[i].key, "brimir_vdp1_upscaling") != 0);
        CHECK(std::strcmp(options->definitions[i].key, "brimir_vdp1_crack_fill") != 0);
    }
}
#endif

#ifdef BRIMIR_VULKAN
TEST_CASE("The renderer and internal resolution texts describe VDP1 on the GPU (Vulkan builds)",
          "[options][libretro]") {
    const struct retro_core_options_v2* options = brimir_get_core_options_v2();
    REQUIRE(options != nullptr);
    const char* renderer = nullptr;
    const char* resolution = nullptr;
    for (int i = 0; options->definitions[i].key != nullptr; ++i) {
        if (std::strcmp(options->definitions[i].key, "brimir_renderer") == 0) {
            renderer = options->definitions[i].info;
        }
        if (std::strcmp(options->definitions[i].key, "brimir_internal_resolution") == 0) {
            resolution = options->definitions[i].info;
        }
    }
    REQUIRE(renderer != nullptr);
    REQUIRE(resolution != nullptr);
    CHECK(std::strstr(renderer, "draws VDP1 (polygons and sprites) and VDP2 (backgrounds) on the GPU") != nullptr);
    CHECK(std::strstr(renderer, "vulkan video driver") != nullptr);
    CHECK(std::strstr(renderer, "Applies when content is loaded") != nullptr);
    CHECK(std::strstr(renderer, "unchanged for now") == nullptr);
    CHECK(std::strstr(resolution, "polygons and sprites (VDP1) when VDP1 Upscaling is on") != nullptr);
    CHECK(std::strstr(resolution, "native resolution for now") == nullptr);
}
#endif

TEST_CASE("Rotation hint: a vertical ST-V game under an explicit rotation that does not upright it", "[options][libretro][stv]") {
    // Shienryu's database rotation is 270; 0 is "None" (the 0.10.0 default, still saved by users of 0.10.0)
    const char* hint = brimir_rotation_hint("0", true, 270);
    REQUIRE(hint != nullptr);
    CHECK(std::strstr(hint, "set Screen Rotation to Auto") != nullptr);
    CHECK(std::strstr(hint, "Quick Menu > Core Options > Video Settings") != nullptr);
    CHECK(brimir_rotation_hint("90", true, 270) != nullptr);
    CHECK(brimir_rotation_hint("180", true, 270) != nullptr);
    CHECK(brimir_rotation_hint("90", true, 90) == nullptr);
    CHECK(brimir_rotation_hint("0", true, 90) != nullptr);
    // an unknown value is read as no rotation, as the core does
    CHECK(brimir_rotation_hint("bogus", true, 270) != nullptr);
}

TEST_CASE("Rotation hint: none under Auto, for Saturn content, for an upright game or a matching rotation",
          "[options][libretro][stv]") {
    CHECK(brimir_rotation_hint("auto", true, 270) == nullptr);
    CHECK(brimir_rotation_hint(nullptr, true, 270) == nullptr);
    CHECK(brimir_rotation_hint("0", false, 0) == nullptr);
    CHECK(brimir_rotation_hint("90", false, 0) == nullptr);
    CHECK(brimir_rotation_hint("0", true, 0) == nullptr);
    CHECK(brimir_rotation_hint("90", true, 0) == nullptr);
    CHECK(brimir_rotation_hint("270", true, 270) == nullptr);
    CHECK(brimir_rotation_hint("90", false, 270) == nullptr);
}

TEST_CASE("input read timing: core option values", "[options][libretro][input-timing]") {
    const struct retro_core_options_v2* options = brimir_get_core_options_v2();
    REQUIRE(options != nullptr);
    const retro_core_option_v2_definition* found = nullptr;
    for (int i = 0; options->definitions[i].key != nullptr; ++i) {
        if (std::strcmp(options->definitions[i].key, "brimir_input_read_timing") == 0) {
            found = &options->definitions[i];
            break;
        }
    }
    REQUIRE(found != nullptr);
    CHECK(std::strcmp(found->desc, "Input Read Timing") == 0);
    REQUIRE(found->category_key != nullptr);
    CHECK(std::strcmp(found->category_key, "input") == 0);
    CHECK(std::strcmp(found->default_value, "game_read") == 0); // the input closest to the game's read; same emulation
    const char* const values[] = {"frame_start", "game_read"};
    for (int i = 0; i < 2; ++i) {
        REQUIRE(found->values[i].value != nullptr);
        CHECK(std::strcmp(found->values[i].value, values[i]) == 0);
    }
    CHECK(found->values[2].value == nullptr);
}
