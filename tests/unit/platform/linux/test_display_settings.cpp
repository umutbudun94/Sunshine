/**
 * @file tests/unit/platform/linux/test_display_settings.cpp
 * @brief Verify Linux display mode parsing, mode selection and the Linux display settings manager.
 */

#ifdef __linux__

  // test includes
  #include "../../../tests_common.h"

  // standard includes
  #include <algorithm>
  #include <chrono>
  #include <cstdio>
  #include <cstdlib>
  #include <fstream>
  #include <map>
  #include <memory>
  #include <optional>
  #include <sstream>
  #include <string>
  #include <thread>
  #include <vector>

  // platform includes
  #include <fcntl.h>
  #include <unistd.h>

  // local includes
  #include "src/platform/linux/display_settings.h"

namespace {
  using namespace platf::display_settings;
  using ApplyResult = display_device::SettingsManagerInterface::ApplyResult;
  using RevertResult = display_device::SettingsManagerInterface::RevertResult;
  using DevicePreparation = display_device::SingleDisplayConfiguration::DevicePreparation;

  /**
   * @brief Output of `xrandr --query` with a primary 1440p monitor, a disconnected port and a 1080p monitor.
   */
  constexpr auto XRANDR_OUTPUT {
    "Screen 0: minimum 8 x 8, current 4480 x 1440, maximum 32767 x 32767\n"
    "DP-1 connected primary 2560x1440+0+0 (normal left inverted right x axis y axis) 597mm x 336mm\n"
    "   2560x1440    143.97*+ 120.00    99.95    59.95  \n"
    "   1920x1080    144.00   119.88    60.00    59.94  \n"
    "   1920x1080i    60.00    59.94  \n"
    "   1280x720      60.00  \n"
    "HDMI-1 disconnected (normal left inverted right x axis y axis)\n"
    "HDMI-2 connected 1920x1080+2560+0 (normal left inverted right x axis y axis) 527mm x 296mm\n"
    "   1920x1080     60.00 +  50.00*\n"
    "   1600x900      60.00  \n"
  };

  /**
   * @brief Output of `wlr-randr` with one enabled and one disabled output.
   */
  constexpr auto WLR_RANDR_OUTPUT {
    "HDMI-A-1 \"Dell Inc. DELL U2414H 5DGXV4A (HDMI-A-1)\"\n"
    "  Make: Dell Inc.\n"
    "  Model: DELL U2414H\n"
    "  Physical size: 530x300 mm\n"
    "  Enabled: yes\n"
    "  Modes:\n"
    "    1920x1080 px, 60.000000 Hz (preferred, current)\n"
    "    1920x1080 px, 59.940002 Hz\n"
    "    1280x720 px, 60.000000 Hz\n"
    "  Position: 0,0\n"
    "  Transform: normal\n"
    "  Scale: 1.000000\n"
    "eDP-1 \"Sharp Corporation 0x1453 (eDP-1)\"\n"
    "  Enabled: no\n"
    "  Modes:\n"
    "    2560x1600 px, 165.000000 Hz (preferred)\n"
  };

  /**
   * @brief Output of `kscreen-doctor --outputs`, including terminal color codes.
   */
  constexpr auto KSCREEN_OUTPUT {
    "\x1b[01;32mOutput: \x1b[0;0m1 DP-1 \x1b[01;32menabled\x1b[0;0m \x1b[01;32mconnected\x1b[0;0m "
    "\x1b[01;32mpriority 1\x1b[0;0m DisplayPort Modes: \x1b[01;32m1:2560x1440@165*!\x1b[0;0m 2:2560x1440@144 "
    "3:1920x1080@60 4:1920x1080@59.94 Geometry: 0,0 2560x1440 Scale: 1 Rotation: 1\n"
    "\x1b[01;32mOutput: \x1b[0;0m2 HDMI-A-1 \x1b[01;31mdisabled\x1b[0;0m \x1b[01;32mconnected\x1b[0;0m "
    "\x1b[01;32mpriority 2\x1b[0;0m HDMI Modes: 1:1920x1080@60!\n"
  };

  /**
   * @brief Persistence that keeps the record in memory and can be told to fail.
   */
  class memory_persistence_t: public display_device::SettingsPersistenceInterface {
  public:
    /**
     * @brief Store a record unless storing is set to fail.
     * @param data Record to store.
     * @return True if the record was stored.
     */
    bool store(const std::vector<std::uint8_t> &data) override {
      if (fail_store) {
        return false;
      }
      record = data;
      return true;
    }

    /**
     * @brief Load the stored record.
     * @return The record, or nothing if none is stored.
     */
    std::optional<std::vector<std::uint8_t>> load() const override {
      return record;
    }

    /**
     * @brief Remove the stored record unless clearing is set to fail.
     * @return True if the record was removed.
     */
    bool clear() override {
      if (fail_clear) {
        return false;
      }
      record.reset();
      return true;
    }

    std::optional<std::vector<std::uint8_t>> record;  ///< Stored record.
    bool fail_store {};  ///< Make store fail.
    bool fail_clear {};  ///< Make clear fail.
  };

  /**
   * @brief Simulated X11 desktop with DP-1 and HDMI-1 that answers xrandr commands and tracks the current mode of DP-1.
   */
  struct fake_desktop_t {
    std::string current {"2560x1440@143.97"};  ///< Current mode of DP-1.
    std::vector<std::vector<std::string>> commands;  ///< Every command that was run.
    bool fail_query {};  ///< Make the query command fail.
    bool fail_set {};  ///< Make mode changes fail.
    bool fail_other {};  ///< Make mode changes of other outputs fail.
    std::map<std::string, std::string, std::less<>> other;  ///< Last mode set on each other output.

    /**
     * @brief Build xrandr output that reflects the current mode.
     * @return Program output.
     */
    std::string query() const {
      const auto mark {[this](const std::string &mode) {
        return current == mode ? std::string {"*"} : std::string {};
      }};
      return "DP-1 connected primary 2560x1440+0+0 (normal) 597mm x 336mm\n"
             "   2560x1440    143.97" +
             mark("2560x1440@143.97") + "+ 59.95" + mark("2560x1440@59.95") + "\n" +
             "   1920x1080    60.00" + mark("1920x1080@60.00") + "   59.94" + mark("1920x1080@59.94") + "\n" +
             "HDMI-1 connected 1920x1080+2560+0 (normal) 527mm x 296mm\n" +
             "   1920x1080    60.00*+\n" +
             "HDMI-2 disconnected (normal)\n";
    }

    /**
     * @brief Runner that sends commands to this desktop.
     * @return Command runner.
     */
    command_runner_t runner() {
      return [this](const std::vector<std::string> &argv) -> std::optional<std::string> {
        commands.push_back(argv);
        if (argv.size() == 2 && argv[1] == "--query") {
          if (fail_query) {
            return std::nullopt;
          }
          return query();
        }
        if (argv.size() == 7 && argv[2] != "DP-1") {
          if (fail_other) {
            return std::nullopt;
          }
          other[argv[2]] = argv[4] + "@" + argv[6];
          return std::string {};
        }
        if (fail_set || argv.size() != 7) {
          return std::nullopt;
        }
        current = argv[4] + "@" + argv[6];
        return std::string {};
      };
    }
  };

  /**
   * @brief Environment reader backed by a map.
   * @param values Variables to expose.
   * @return Environment reader.
   */
  env_getter_t fake_env(std::map<std::string, std::string, std::less<>> values) {
    return [values = std::move(values)](std::string_view name) -> std::optional<std::string> {
      if (const auto it {values.find(name)}; it != values.end()) {
        return it->second;
      }
      return std::nullopt;
    };
  }

  /**
   * @brief Runner that always succeeds without output.
   * @return Command runner.
   */
  command_runner_t succeeding_runner() {
    return [](const std::vector<std::string> &) -> std::optional<std::string> {
      return std::string {};
    };
  }

  /**
   * @brief Runner that always fails.
   * @return Command runner.
   */
  command_runner_t failing_runner() {
    return [](const std::vector<std::string> &) -> std::optional<std::string> {
      return std::nullopt;
    };
  }

  /**
   * @brief Configuration that requests a resolution and refresh rate.
   * @param width Requested width.
   * @param height Requested height.
   * @param fps Requested refresh rate.
   * @return Display configuration.
   */
  display_device::SingleDisplayConfiguration request(unsigned int width, unsigned int height, double fps) {
    display_device::SingleDisplayConfiguration config;
    config.m_device_prep = DevicePreparation::VerifyOnly;
    config.m_resolution = display_device::Resolution {width, height};
    config.m_refresh_rate = fps;
    return config;
  }

  /**
   * @brief Output with the given modes, the first one current.
   * @param modes Modes as width, height and refresh rate.
   * @return Output.
   */
  output_t output_with(const std::vector<display_mode_t> &modes) {
    output_t output;
    output.name = "DP-1";
    output.connected = true;
    output.enabled = true;
    output.modes = modes;
    return output;
  }
}  // namespace

TEST(LinuxDisplaySettingsParse, XrandrReadsOutputsModesAndFlags) {
  const auto outputs {parse_xrandr(XRANDR_OUTPUT)};
  ASSERT_EQ(outputs.size(), 3U);

  EXPECT_EQ(outputs[0].name, "DP-1");
  EXPECT_TRUE(outputs[0].connected);
  EXPECT_TRUE(outputs[0].primary);
  EXPECT_TRUE(outputs[0].enabled);
  ASSERT_EQ(outputs[0].modes.size(), 9U);  // the interlaced mode is skipped
  EXPECT_EQ(outputs[0].modes[0].width, 2560U);
  EXPECT_DOUBLE_EQ(outputs[0].modes[0].refresh_rate, 143.97);
  EXPECT_TRUE(outputs[0].modes[0].current);
  EXPECT_TRUE(outputs[0].modes[0].preferred);
  EXPECT_FALSE(outputs[0].modes[1].current);

  EXPECT_FALSE(outputs[1].connected);
  EXPECT_FALSE(outputs[1].enabled);
  EXPECT_TRUE(outputs[1].modes.empty());

  ASSERT_EQ(outputs[2].modes.size(), 3U);
  EXPECT_TRUE(outputs[2].modes[0].preferred);  // "60.00 +" with a space before the plus
  EXPECT_FALSE(outputs[2].modes[0].current);
  EXPECT_TRUE(outputs[2].modes[1].current);
  EXPECT_FALSE(outputs[2].primary);
  ASSERT_TRUE(outputs[2].current_mode());
  EXPECT_DOUBLE_EQ(outputs[2].current_mode()->refresh_rate, 50.0);
}

TEST(LinuxDisplaySettingsParse, XrandrIgnoresUnrelatedLines) {
  const auto outputs {parse_xrandr("   1920x1080  60.00*\nnot an output line\n\nDP-2 connected\n   bogus 60.00\n   800x600  abc  60.00\n")};
  ASSERT_EQ(outputs.size(), 1U);
  ASSERT_EQ(outputs[0].modes.size(), 1U);
  EXPECT_EQ(outputs[0].modes[0].width, 800U);
  EXPECT_FALSE(outputs[0].enabled);
}

TEST(LinuxDisplaySettingsParse, WlrRandrReadsEnabledAndModes) {
  const auto outputs {parse_wlr_randr(WLR_RANDR_OUTPUT)};
  ASSERT_EQ(outputs.size(), 2U);

  EXPECT_EQ(outputs[0].name, "HDMI-A-1");
  EXPECT_TRUE(outputs[0].connected);
  EXPECT_TRUE(outputs[0].enabled);
  ASSERT_EQ(outputs[0].modes.size(), 3U);
  EXPECT_TRUE(outputs[0].modes[0].current);
  EXPECT_TRUE(outputs[0].modes[0].preferred);
  EXPECT_NEAR(outputs[0].modes[1].refresh_rate, 59.94, 0.001);
  EXPECT_FALSE(outputs[0].modes[1].current);

  EXPECT_EQ(outputs[1].name, "eDP-1");
  EXPECT_FALSE(outputs[1].enabled);
  ASSERT_EQ(outputs[1].modes.size(), 1U);
  EXPECT_FALSE(outputs[1].current_mode());
}

TEST(LinuxDisplaySettingsParse, WlrRandrIgnoresLinesOutsideModes) {
  const auto outputs {parse_wlr_randr("  Enabled: yes\nDP-3 \"x\"\n  Enabled\n  Modes:\n    1024x768 px, abc Hz\n    1024x768 px, 75.000000 Hz (current)\n    oops\n    800x600 px, 60.000000 Hz\n")};
  ASSERT_EQ(outputs.size(), 1U);
  EXPECT_FALSE(outputs[0].enabled);
  ASSERT_EQ(outputs[0].modes.size(), 1U);
  EXPECT_EQ(outputs[0].modes[0].width, 1024U);
  EXPECT_TRUE(outputs[0].modes[0].current);
}

TEST(LinuxDisplaySettingsParse, KscreenDoctorReadsIdsAndStripsColors) {
  const auto outputs {parse_kscreen_doctor(KSCREEN_OUTPUT)};
  ASSERT_EQ(outputs.size(), 2U);

  EXPECT_EQ(outputs[0].name, "DP-1");
  EXPECT_TRUE(outputs[0].enabled);
  EXPECT_TRUE(outputs[0].connected);
  EXPECT_TRUE(outputs[0].primary);
  ASSERT_EQ(outputs[0].modes.size(), 4U);
  EXPECT_EQ(outputs[0].modes[0].id, "1");
  EXPECT_TRUE(outputs[0].modes[0].current);
  EXPECT_TRUE(outputs[0].modes[0].preferred);
  EXPECT_NEAR(outputs[0].modes[3].refresh_rate, 59.94, 0.001);
  EXPECT_EQ(outputs[0].modes[3].id, "4");

  EXPECT_EQ(outputs[1].name, "HDMI-A-1");
  EXPECT_FALSE(outputs[1].enabled);
  EXPECT_FALSE(outputs[1].primary);
  ASSERT_EQ(outputs[1].modes.size(), 1U);
  EXPECT_TRUE(outputs[1].modes[0].preferred);
}

TEST(LinuxDisplaySettingsParse, KscreenDoctorHandlesEdgeCases) {
  EXPECT_TRUE(parse_kscreen_doctor("1:1920x1080@60 Output: 1").empty());
  const auto outputs {parse_kscreen_doctor("Output: 1 DP-1 enabled disconnected primary :1x1@1 x:1920x1080@ 2:@60 a:b@c 5:1280x720@60")};
  ASSERT_EQ(outputs.size(), 1U);
  EXPECT_FALSE(outputs[0].connected);
  EXPECT_TRUE(outputs[0].primary);
  ASSERT_EQ(outputs[0].modes.size(), 1U);
  EXPECT_EQ(outputs[0].modes[0].id, "5");
}

TEST(LinuxDisplaySettingsParse, DispatchesByBackend) {
  EXPECT_EQ(parse_outputs(backend_e::xrandr, XRANDR_OUTPUT).size(), 3U);
  EXPECT_EQ(parse_outputs(backend_e::wlr_randr, WLR_RANDR_OUTPUT).size(), 2U);
  EXPECT_EQ(parse_outputs(backend_e::kscreen_doctor, KSCREEN_OUTPUT).size(), 2U);
  EXPECT_EQ(query_command(backend_e::xrandr), (std::vector<std::string> {"xrandr", "--query"}));
  EXPECT_EQ(query_command(backend_e::wlr_randr), (std::vector<std::string> {"wlr-randr"}));
  EXPECT_EQ(query_command(backend_e::kscreen_doctor), (std::vector<std::string> {"kscreen-doctor", "--outputs"}));
}

TEST(LinuxDisplaySettingsBackend, NamesRoundTrip) {
  for (const auto backend : {backend_e::xrandr, backend_e::wlr_randr, backend_e::kscreen_doctor}) {
    EXPECT_EQ(parse_backend_name(backend_name(backend)), backend);
  }
  EXPECT_FALSE(parse_backend_name("auto"));
  EXPECT_FALSE(parse_backend_name(""));
  EXPECT_FALSE(parse_backend_name("gnome"));
}

TEST(LinuxDisplaySettingsBackend, DetectsTheDesktopTool) {
  EXPECT_EQ(detect_backend(fake_env({{"XDG_CURRENT_DESKTOP", "KDE"}, {"WAYLAND_DISPLAY", "wayland-0"}}), failing_runner()), backend_e::kscreen_doctor);
  EXPECT_EQ(detect_backend(fake_env({{"XDG_CURRENT_DESKTOP", "Plasma:kde"}, {"DISPLAY", ":0"}}), failing_runner()), backend_e::kscreen_doctor);
  EXPECT_EQ(detect_backend(fake_env({{"XDG_CURRENT_DESKTOP", "sway"}, {"WAYLAND_DISPLAY", "wayland-1"}}), succeeding_runner()), backend_e::wlr_randr);
  EXPECT_FALSE(detect_backend(fake_env({{"XDG_CURRENT_DESKTOP", "GNOME"}, {"WAYLAND_DISPLAY", "wayland-0"}, {"DISPLAY", ":0"}}), failing_runner()));
  EXPECT_EQ(detect_backend(fake_env({{"XDG_CURRENT_DESKTOP", "XFCE"}, {"WAYLAND_DISPLAY", ""}, {"DISPLAY", ":1"}}), failing_runner()), backend_e::xrandr);
  EXPECT_FALSE(detect_backend(fake_env({{"DISPLAY", ""}}), succeeding_runner()));
  EXPECT_FALSE(detect_backend(fake_env({}), succeeding_runner()));
}

TEST(LinuxDisplaySettingsMode, PrefersExactResolutionAndClosestRate) {
  const auto output {output_with({{2560, 1440, 144.0, true, true, {}}, {1920, 1080, 59.94, false, false, {}}, {1920, 1080, 60.0, false, false, {}}, {1920, 1080, 120.0, false, false, {}}})};

  const auto mode {choose_mode(output, display_device::Resolution {1920, 1080}, 60.0)};
  ASSERT_TRUE(mode);
  EXPECT_EQ(mode->width, 1920U);
  EXPECT_DOUBLE_EQ(mode->refresh_rate, 60.0);

  const auto fast {choose_mode(output, display_device::Resolution {1920, 1080}, 110.0)};
  ASSERT_TRUE(fast);
  EXPECT_DOUBLE_EQ(fast->refresh_rate, 120.0);
}

TEST(LinuxDisplaySettingsMode, BreaksRateTiesTowardsTheHigherRate) {
  const auto output {output_with({{1920, 1080, 50.0, true, false, {}}, {1920, 1080, 70.0, false, false, {}}})};
  const auto mode {choose_mode(output, display_device::Resolution {1920, 1080}, 60.0)};
  ASSERT_TRUE(mode);
  EXPECT_DOUBLE_EQ(mode->refresh_rate, 70.0);
}

TEST(LinuxDisplaySettingsMode, FallsBackToTheClosestAspectRatioAndSize) {
  const auto output {output_with({{3840, 2160, 60.0, true, true, {}}, {2560, 1600, 60.0, false, false, {}}, {1920, 1200, 60.0, false, false, {}}, {1920, 1080, 60.0, false, false, {}}})};

  // 2520x1680 is 3:2; 16:10 modes are closer than 16:9 ones, and 2560x1600 is closest in size.
  const auto mode {choose_mode(output, display_device::Resolution {2520, 1680}, 90.0)};
  ASSERT_TRUE(mode);
  EXPECT_EQ(mode->width, 2560U);
  EXPECT_EQ(mode->height, 1600U);
}

TEST(LinuxDisplaySettingsMode, KeepsTheCurrentModeWithoutARequest) {
  const auto output {output_with({{1920, 1080, 60.0, false, false, {}}, {2560, 1440, 144.0, true, false, {}}, {2560, 1440, 60.0, false, false, {}}})};
  const auto rate_only {choose_mode(output, std::nullopt, 60.0)};
  ASSERT_TRUE(rate_only);
  EXPECT_EQ(rate_only->width, 2560U);
  EXPECT_DOUBLE_EQ(rate_only->refresh_rate, 60.0);

  const auto resolution_only {choose_mode(output, display_device::Resolution {1920, 1080}, std::nullopt)};
  ASSERT_TRUE(resolution_only);
  EXPECT_EQ(resolution_only->width, 1920U);
}

TEST(LinuxDisplaySettingsMode, UsesThePreferredModeWhenTheOutputIsOff) {
  auto output {output_with({{1280, 720, 60.0, false, false, {}}, {1920, 1080, 60.0, false, true, {}}})};
  const auto mode {choose_mode(output, std::nullopt, std::nullopt)};
  ASSERT_TRUE(mode);
  EXPECT_EQ(mode->width, 1920U);

  output.modes[1].preferred = false;
  const auto first {choose_mode(output, std::nullopt, std::nullopt)};
  ASSERT_TRUE(first);
  EXPECT_EQ(first->width, 1280U);

  EXPECT_FALSE(choose_mode(output_with({}), display_device::Resolution {1920, 1080}, 60.0));
}

TEST(LinuxDisplaySettingsCommand, BuildsArgumentVectorsForEachBackend) {
  const display_mode_t mode {1920, 1080, 59.94, false, false, "4"};
  EXPECT_EQ(set_mode_command(backend_e::xrandr, "DP-1", mode), (std::vector<std::string> {"xrandr", "--output", "DP-1", "--mode", "1920x1080", "--rate", "59.94"}));
  EXPECT_EQ(set_mode_command(backend_e::wlr_randr, "HDMI-A-1", mode), (std::vector<std::string> {"wlr-randr", "--output", "HDMI-A-1", "--mode", "1920x1080@59.940Hz"}));
  EXPECT_EQ(set_mode_command(backend_e::kscreen_doctor, "DP-1", mode), (std::vector<std::string> {"kscreen-doctor", "output.DP-1.mode.4"}));

  const display_mode_t without_id {2560, 1440, 143.97, false, false, {}};
  EXPECT_EQ(set_mode_command(backend_e::kscreen_doctor, "DP-1", without_id), (std::vector<std::string> {"kscreen-doctor", "output.DP-1.mode.2560x1440@144"}));
}

TEST(LinuxDisplaySettingsCommand, RejectsUnsafeOutputNames) {
  EXPECT_TRUE(is_safe_output_name("HDMI-A-1"));
  EXPECT_TRUE(is_safe_output_name("DVI_I.1"));
  EXPECT_FALSE(is_safe_output_name(""));
  EXPECT_FALSE(is_safe_output_name("--verbose"));
  EXPECT_FALSE(is_safe_output_name("DP-1; rm -rf ~"));
  EXPECT_FALSE(is_safe_output_name(std::string(65, 'a')));
  EXPECT_FALSE(set_mode_command(backend_e::xrandr, "$(reboot)", {1920, 1080, 60.0, false, false, {}}));
}

TEST(LinuxDisplaySettingsCommand, RunsProgramsWithoutAShell) {
  EXPECT_EQ(run_command({"echo", "hello; world"}), std::optional<std::string> {"hello; world\n"});
  EXPECT_FALSE(run_command({"false"}));
  EXPECT_FALSE(run_command({"sunshine-command-that-does-not-exist"}));
  EXPECT_FALSE(run_command({}));
}

TEST(LinuxDisplaySettingsCommand, StopsProgramsThatHang) {
  const auto start {std::chrono::steady_clock::now()};
  EXPECT_FALSE(run_command_with_timeout({"sleep", "10"}, std::chrono::milliseconds {200}));
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds {5});
  EXPECT_EQ(run_command_with_timeout({"echo", "in time"}, std::chrono::milliseconds {5000}), std::optional<std::string> {"in time\n"});
}

TEST(LinuxDisplaySettingsCommand, StopsProgramsThatCloseTheirOutputAndKeepRunning) {
  const auto start {std::chrono::steady_clock::now()};
  EXPECT_FALSE(run_command_with_timeout({"sh", "-c", "exec >&-; sleep 10"}, std::chrono::milliseconds {200}));
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds {5});
}

TEST(LinuxDisplaySettingsCommand, ReturnsWhenTheToolExitsBeforeItsBackgroundPrograms) {
  // The background sleep keeps the output open, but the tool itself has finished successfully.
  const auto start {std::chrono::steady_clock::now()};
  EXPECT_EQ(run_command_with_timeout({"sh", "-c", "sleep 3 & echo done"}, std::chrono::milliseconds {2000}), std::optional<std::string> {"done\n"});
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::milliseconds {1500});
}

TEST(LinuxDisplaySettingsCommand, StopsProgramsStartedByAProgramThatHangs) {
  char path[] {"/tmp/sunshine-display-settings-XXXXXX"};
  const int file {mkstemp(path)};
  ASSERT_GE(file, 0);
  close(file);

  // The shell starts a helper, writes its process id to the file and waits for it.
  const std::string script {"sleep 30 & echo $! > " + std::string {path} + "; wait"};
  EXPECT_FALSE(run_command_with_timeout({"sh", "-c", script}, std::chrono::milliseconds {300}));

  std::ifstream pid_file {path};
  pid_t helper {};
  ASSERT_TRUE(pid_file >> helper);
  std::remove(path);

  // The helper was in the same process group, so it was stopped too; it is gone or only waits to be reaped.
  bool stopped {false};
  for (int attempt {0}; attempt < 100 && !stopped; ++attempt) {
    std::ifstream stat {"/proc/" + std::to_string(helper) + "/stat"};
    std::string pid_text;
    std::string name;
    char state {};
    stopped = !(stat >> pid_text >> name >> state) || state == 'Z';
    if (!stopped) {
      std::this_thread::sleep_for(std::chrono::milliseconds {20});
    }
  }
  EXPECT_TRUE(stopped);
}

  #if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 34))
TEST(LinuxDisplaySettingsCommand, DoesNotPassOpenFilesToPrograms) {
  const int file {open("/dev/null", O_RDONLY)};
  ASSERT_GE(file, 0);
  const int leaked {dup2(file, 87)};
  ASSERT_EQ(leaked, 87);

  const auto listing {run_command({"ls", "/proc/self/fd"})};
  ASSERT_TRUE(listing);
  std::istringstream lines {*listing};
  std::vector<std::string> fds;
  for (std::string line; std::getline(lines, line);) {
    fds.push_back(line);
  }
  EXPECT_EQ(std::count(fds.begin(), fds.end(), "87"), 0);
  EXPECT_EQ(std::count(fds.begin(), fds.end(), "1"), 1);

  close(leaked);
  close(file);
}
  #endif

TEST(LinuxDisplaySettingsCommand, ReadsEnvironmentAndRefreshRates) {
  ASSERT_EQ(setenv("SUNSHINE_DISPLAY_SETTINGS_TEST", "value", 1), 0);
  EXPECT_EQ(read_env("SUNSHINE_DISPLAY_SETTINGS_TEST"), std::optional<std::string> {"value"});
  ASSERT_EQ(unsetenv("SUNSHINE_DISPLAY_SETTINGS_TEST"), 0);
  EXPECT_FALSE(read_env("SUNSHINE_DISPLAY_SETTINGS_TEST"));

  EXPECT_DOUBLE_EQ(to_hz(display_device::FloatingPoint {120.0}), 120.0);
  EXPECT_NEAR(to_hz(display_device::FloatingPoint {display_device::Rational {60000, 1001}}), 59.94, 0.001);
  EXPECT_DOUBLE_EQ(to_hz(display_device::FloatingPoint {display_device::Rational {60, 0}}), 0.0);
}

TEST(LinuxDisplaySettingsPersistence, SavedModeRoundTrips) {
  const saved_mode_t saved {backend_e::kscreen_doctor, "DP-1", {2560, 1440, 143.97, true, false, "7"}};
  const auto restored {deserialize_saved_mode(serialize_saved_mode(saved))};
  ASSERT_TRUE(restored);
  EXPECT_EQ(restored->backend, backend_e::kscreen_doctor);
  EXPECT_EQ(restored->output, "DP-1");
  EXPECT_EQ(restored->mode.width, 2560U);
  EXPECT_EQ(restored->mode.height, 1440U);
  EXPECT_NEAR(restored->mode.refresh_rate, 143.97, 0.000001);
  EXPECT_EQ(restored->mode.id, "7");
}

TEST(LinuxDisplaySettingsPersistence, RejectsDamagedRecords) {
  const auto bytes {[](const std::string &text) {
    return std::vector<std::uint8_t> {text.begin(), text.end()};
  }};
  EXPECT_FALSE(deserialize_saved_mode({}));
  EXPECT_FALSE(deserialize_saved_mode(bytes("something else\nxrandr\nDP-1\n1920 1080 60\n")));
  EXPECT_FALSE(deserialize_saved_mode(bytes("sunshine-linux-display-mode 1\ngnome\nDP-1\n1920 1080 60\n")));
  EXPECT_FALSE(deserialize_saved_mode(bytes("sunshine-linux-display-mode 1\nxrandr\nDP 1\n1920 1080 60\n")));
  EXPECT_FALSE(deserialize_saved_mode(bytes("sunshine-linux-display-mode 1\nxrandr\nDP-1\n1920 1080\n")));
  EXPECT_FALSE(deserialize_saved_mode(bytes("sunshine-linux-display-mode 1\nxrandr\nDP-1\n0 1080 60\n")));
  EXPECT_FALSE(deserialize_saved_mode(bytes("sunshine-linux-display-mode 1\nxrandr\nDP-1\n1920 1080 -60\n")));
  const auto without_id {deserialize_saved_mode(bytes("sunshine-linux-display-mode 1\nxrandr\nDP-1\n1920 1080 60\n"))};
  ASSERT_TRUE(without_id);
  EXPECT_TRUE(without_id->mode.id.empty());
}

TEST(LinuxDisplaySettingsOutput, SelectsOutputsByPrimaryNameAndIndex) {
  const auto outputs {parse_xrandr(XRANDR_OUTPUT)};
  EXPECT_EQ(select_output(outputs, ""), 0U);
  EXPECT_EQ(select_output(outputs, "HDMI-2"), 2U);
  EXPECT_EQ(select_output(outputs, "1"), 2U);  // the second connected output
  EXPECT_EQ(select_output(outputs, "0"), 0U);
  EXPECT_FALSE(select_output(outputs, "HDMI-1"));  // disconnected
  EXPECT_FALSE(select_output(outputs, "5"));
  EXPECT_FALSE(select_output(outputs, "VGA-1"));

  auto no_primary {outputs};
  no_primary[0].primary = false;
  no_primary[0].enabled = false;
  EXPECT_EQ(select_output(no_primary, ""), 2U);
  no_primary[2].enabled = false;
  EXPECT_FALSE(select_output(no_primary, ""));
}

TEST(LinuxDisplaySettingsManager, ChangesTheModeAndRestoresTheOriginal) {
  fake_desktop_t desktop;
  auto persistence {std::make_shared<memory_persistence_t>()};
  linux_settings_manager_t manager {backend_e::xrandr, desktop.runner(), fake_env({}), persistence};

  EXPECT_EQ(manager.applySettings(request(1920, 1080, 60.0)), ApplyResult::Ok);
  EXPECT_EQ(desktop.current, "1920x1080@60.00");
  ASSERT_TRUE(persistence->record);

  // A second change keeps the user's original mode in the record.
  EXPECT_EQ(manager.applySettings(request(1920, 1080, 59.94)), ApplyResult::Ok);
  EXPECT_EQ(desktop.current, "1920x1080@59.94");
  const auto saved {deserialize_saved_mode(*persistence->record)};
  ASSERT_TRUE(saved);
  EXPECT_EQ(saved->mode.width, 2560U);

  EXPECT_EQ(manager.revertSettings(), RevertResult::Ok);
  EXPECT_EQ(desktop.current, "2560x1440@143.97");
  EXPECT_FALSE(persistence->record);
  EXPECT_EQ(manager.revertSettings(), RevertResult::Ok);
}

TEST(LinuxDisplaySettingsManager, RestoresAfterARestartFromThePersistenceFile) {
  fake_desktop_t desktop;
  auto persistence {std::make_shared<memory_persistence_t>()};
  {
    linux_settings_manager_t before_crash {backend_e::xrandr, desktop.runner(), fake_env({}), persistence};
    EXPECT_EQ(before_crash.applySettings(request(1920, 1080, 60.0)), ApplyResult::Ok);
  }
  linux_settings_manager_t after_restart {backend_e::xrandr, desktop.runner(), fake_env({}), persistence};
  EXPECT_EQ(after_restart.revertSettings(), RevertResult::Ok);
  EXPECT_EQ(desktop.current, "2560x1440@143.97");
}

TEST(LinuxDisplaySettingsManager, SkipsUnneededChanges) {
  fake_desktop_t desktop;
  auto persistence {std::make_shared<memory_persistence_t>()};
  linux_settings_manager_t manager {backend_e::xrandr, desktop.runner(), fake_env({}), persistence};

  display_device::SingleDisplayConfiguration verify_only;
  EXPECT_EQ(manager.applySettings(verify_only), ApplyResult::Ok);
  EXPECT_EQ(manager.applySettings(request(2560, 1440, 143.97)), ApplyResult::Ok);
  EXPECT_FALSE(persistence->record);
  for (const auto &command : desktop.commands) {
    EXPECT_EQ(command.size(), 2U);  // only queries were run
  }
}

TEST(LinuxDisplaySettingsManager, ReportsFailures) {
  auto persistence {std::make_shared<memory_persistence_t>()};

  linux_settings_manager_t no_tool {std::nullopt, failing_runner(), fake_env({}), persistence};
  EXPECT_EQ(no_tool.applySettings(request(1920, 1080, 60.0)), ApplyResult::DisplayModePrepFailed);
  EXPECT_TRUE(no_tool.enumAvailableDevices().empty());

  // GNOME on Wayland has no built-in command-line display tool.
  linux_settings_manager_t gnome {std::nullopt, failing_runner(), fake_env({{"XDG_CURRENT_DESKTOP", "ubuntu:GNOME"}, {"WAYLAND_DISPLAY", "wayland-0"}}), persistence};
  EXPECT_EQ(gnome.applySettings(request(1920, 1080, 60.0)), ApplyResult::DisplayModePrepFailed);

  fake_desktop_t desktop;
  linux_settings_manager_t manager {backend_e::xrandr, desktop.runner(), fake_env({}), persistence};
  desktop.fail_query = true;
  EXPECT_EQ(manager.applySettings(request(1920, 1080, 60.0)), ApplyResult::ApiTemporarilyUnavailable);
  EXPECT_TRUE(manager.enumAvailableDevices().empty());
  desktop.fail_query = false;

  auto missing {request(1920, 1080, 60.0)};
  missing.m_device_id = "HDMI-2";  // disconnected
  EXPECT_EQ(manager.applySettings(missing), ApplyResult::DevicePrepFailed);

  persistence->fail_store = true;
  EXPECT_EQ(manager.applySettings(request(1920, 1080, 60.0)), ApplyResult::PersistenceSaveFailed);
  persistence->fail_store = false;

  desktop.fail_set = true;
  EXPECT_EQ(manager.applySettings(request(1920, 1080, 60.0)), ApplyResult::DisplayModePrepFailed);
  EXPECT_EQ(manager.revertSettings(), RevertResult::RevertingDisplayModesFailed);
  EXPECT_TRUE(persistence->record);
  desktop.fail_set = false;

  persistence->fail_clear = true;
  EXPECT_EQ(manager.revertSettings(), RevertResult::PersistenceSaveFailed);
  EXPECT_FALSE(manager.resetPersistence());
  persistence->fail_clear = false;
  EXPECT_TRUE(manager.resetPersistence());
  EXPECT_FALSE(persistence->record);
}

TEST(LinuxDisplaySettingsManager, HandlesOutputsThatAreOffOrHaveNoModes) {
  auto persistence {std::make_shared<memory_persistence_t>()};
  const auto runner {[](const std::vector<std::string> &) -> std::optional<std::string> {
    return std::string {"DP-1 connected primary (normal)\n   1920x1080  60.00\n"};
  }};
  linux_settings_manager_t manager {backend_e::xrandr, runner, fake_env({}), persistence};
  EXPECT_EQ(manager.applySettings(request(1920, 1080, 60.0)), ApplyResult::DevicePrepFailed);

  auto named {request(1920, 1080, 60.0)};
  named.m_device_id = "DP-1";
  EXPECT_EQ(manager.applySettings(named), ApplyResult::DevicePrepFailed);
}

TEST(LinuxDisplaySettingsManager, IgnoresUnsupportedOptionsAndDamagedRecords) {
  fake_desktop_t desktop;
  auto persistence {std::make_shared<memory_persistence_t>()};
  linux_settings_manager_t manager {backend_e::xrandr, desktop.runner(), fake_env({}), persistence};

  auto config {request(1920, 1080, 60.0)};
  config.m_device_prep = DevicePreparation::EnsureOnlyDisplay;
  config.m_hdr_state = display_device::HdrState::Enabled;
  EXPECT_EQ(manager.applySettings(config), ApplyResult::Ok);
  EXPECT_EQ(desktop.current, "1920x1080@60.00");

  const std::string damaged {"not a record"};
  persistence->record = std::vector<std::uint8_t> {damaged.begin(), damaged.end()};
  EXPECT_EQ(manager.revertSettings(), RevertResult::Ok);
  EXPECT_FALSE(persistence->record);

  persistence->record = std::vector<std::uint8_t> {damaged.begin(), damaged.end()};
  persistence->fail_clear = true;
  EXPECT_EQ(manager.revertSettings(), RevertResult::PersistenceSaveFailed);
}

TEST(LinuxDisplaySettingsManager, ListsConnectedOutputsAndKeepsCaptureNames) {
  const auto runner {[](const std::vector<std::string> &) -> std::optional<std::string> {
    return std::string {XRANDR_OUTPUT};
  }};
  linux_settings_manager_t manager {std::nullopt, runner, fake_env({{"DISPLAY", ":0"}}), std::make_shared<memory_persistence_t>()};

  const auto devices {manager.enumAvailableDevices()};
  ASSERT_EQ(devices.size(), 2U);
  EXPECT_EQ(devices[0].m_device_id, "DP-1");
  ASSERT_TRUE(devices[0].m_info);
  EXPECT_EQ(devices[0].m_info->m_resolution.m_width, 2560U);
  EXPECT_TRUE(devices[0].m_info->m_primary);
  EXPECT_EQ(devices[1].m_device_id, "HDMI-2");
  ASSERT_TRUE(devices[1].m_info);
  EXPECT_FALSE(devices[1].m_info->m_primary);

  EXPECT_EQ(manager.getDisplayName("0"), "0");
  EXPECT_EQ(manager.getDisplayName("DP-1"), "DP-1");
}

TEST(LinuxDisplaySettingsManager, ListsOutputsThatAreOffWithoutModeInfo) {
  const auto runner {[](const std::vector<std::string> &) -> std::optional<std::string> {
    return std::string {"DP-1 connected (normal)\n   1920x1080  60.00\n"};
  }};
  linux_settings_manager_t manager {backend_e::xrandr, runner, fake_env({}), std::make_shared<memory_persistence_t>()};
  const auto devices {manager.enumAvailableDevices()};
  ASSERT_EQ(devices.size(), 1U);
  EXPECT_FALSE(devices[0].m_info);
}

TEST(LinuxDisplaySettingsParse, AcceptsWindowsLineEndingsAndSkipsZeroRates) {
  const auto outputs {parse_xrandr("DP-1 connected primary\r\n   1920x1080  0.00  60.00*\r\n")};
  ASSERT_EQ(outputs.size(), 1U);
  ASSERT_EQ(outputs[0].modes.size(), 1U);
  EXPECT_TRUE(outputs[0].modes[0].current);
  EXPECT_TRUE(outputs[0].primary);
}

TEST(LinuxDisplaySettingsManager, UsesTheClosestModeForUnsupportedResolutions) {
  fake_desktop_t desktop;
  auto persistence {std::make_shared<memory_persistence_t>()};
  linux_settings_manager_t manager {backend_e::xrandr, desktop.runner(), fake_env({}), persistence};

  // The fake monitor has no 1280x720 mode; 1920x1080 has the same aspect ratio and is the closest size.
  EXPECT_EQ(manager.applySettings(request(1280, 720, 60.0)), ApplyResult::Ok);
  EXPECT_EQ(desktop.current, "1920x1080@60.00");
}

TEST(LinuxDisplaySettingsManager, RestoresAnotherDisplayBeforeChangingThisOne) {
  fake_desktop_t desktop;
  auto persistence {std::make_shared<memory_persistence_t>()};
  // An earlier stream changed HDMI-1 and its revert failed, so its original mode is still saved.
  persistence->record = serialize_saved_mode({backend_e::xrandr, "HDMI-1", {1920, 1080, 60.0, true, false, {}}});
  linux_settings_manager_t manager {backend_e::xrandr, desktop.runner(), fake_env({}), persistence};

  // DP-1 is not changed while HDMI-1 cannot be restored, so the saved record still matches a display.
  desktop.fail_other = true;
  EXPECT_EQ(manager.applySettings(request(1920, 1080, 60.0)), ApplyResult::DisplayModePrepFailed);
  EXPECT_EQ(desktop.current, "2560x1440@143.97");
  ASSERT_TRUE(persistence->record);
  EXPECT_EQ(deserialize_saved_mode(*persistence->record)->output, "HDMI-1");

  // Once HDMI-1 is restored, the original mode of DP-1 is saved and restored later.
  desktop.fail_other = false;
  EXPECT_EQ(manager.applySettings(request(1920, 1080, 60.0)), ApplyResult::Ok);
  EXPECT_EQ(desktop.other["HDMI-1"], "1920x1080@60.00");
  EXPECT_EQ(desktop.current, "1920x1080@60.00");
  const auto saved {deserialize_saved_mode(*persistence->record)};
  ASSERT_TRUE(saved);
  EXPECT_EQ(saved->output, "DP-1");
  EXPECT_EQ(saved->mode.width, 2560U);

  EXPECT_EQ(manager.revertSettings(), RevertResult::Ok);
  EXPECT_EQ(desktop.current, "2560x1440@143.97");
  EXPECT_FALSE(persistence->record);
}

TEST(LinuxDisplaySettingsManager, DropsRecordsThatCanNoLongerBeRestored) {
  const std::vector<saved_mode_t> stale_records {
    {backend_e::xrandr, "DP-9", {1920, 1080, 60.0, true, false, {}}},
    {backend_e::xrandr, "HDMI-2", {1920, 1080, 60.0, true, false, {}}},
    {backend_e::wlr_randr, "HDMI-1", {1920, 1080, 60.0, true, false, {}}},
    {backend_e::wlr_randr, "DP-1", {1920, 1080, 60.0, true, false, {}}},
  };
  for (const auto &stale : stale_records) {
    fake_desktop_t desktop;
    auto persistence {std::make_shared<memory_persistence_t>()};
    // DP-9 is gone, HDMI-2 is listed but unplugged, and the wlr-randr records are from a Wayland session,
    // even the one for DP-1; none of them can be restored with xrandr now.
    persistence->record = serialize_saved_mode(stale);
    linux_settings_manager_t manager {backend_e::xrandr, desktop.runner(), fake_env({}), persistence};

    EXPECT_EQ(manager.applySettings(request(1920, 1080, 60.0)), ApplyResult::Ok);
    EXPECT_EQ(desktop.current, "1920x1080@60.00");
    EXPECT_TRUE(desktop.other.empty());
    const auto saved {deserialize_saved_mode(*persistence->record)};
    ASSERT_TRUE(saved);
    EXPECT_EQ(saved->output, "DP-1");
    EXPECT_EQ(saved->backend, backend_e::xrandr);
    EXPECT_EQ(saved->mode.width, 2560U);

    EXPECT_EQ(manager.revertSettings(), RevertResult::Ok);
    EXPECT_EQ(desktop.current, "2560x1440@143.97");
  }
}

TEST(LinuxDisplaySettingsManager, ReportsWhenAStaleRecordCannotBeDropped) {
  fake_desktop_t desktop;
  auto persistence {std::make_shared<memory_persistence_t>()};
  persistence->record = serialize_saved_mode({backend_e::xrandr, "DP-9", {1920, 1080, 60.0, true, false, {}}});
  persistence->fail_clear = true;
  linux_settings_manager_t manager {backend_e::xrandr, desktop.runner(), fake_env({}), persistence};

  EXPECT_EQ(manager.applySettings(request(1920, 1080, 60.0)), ApplyResult::PersistenceSaveFailed);
  EXPECT_EQ(desktop.current, "2560x1440@143.97");
}

TEST(LinuxDisplaySettingsDesktop, ReadsTheRealXrandrOutput) {
  const auto text {run_command({"xrandr", "--query"})};
  if (!read_env("DISPLAY") || !text) {
    GTEST_SKIP() << "No X server with xrandr is available";
  }
  BOOST_LOG(tests) << "xrandr --query:\n"
                   << *text;

  const auto outputs {parse_outputs(backend_e::xrandr, *text)};
  ASSERT_FALSE(outputs.empty());
  const auto connected {std::count_if(outputs.begin(), outputs.end(), [](const output_t &output) {
    return output.connected;
  })};
  EXPECT_GE(connected, 1);

  linux_settings_manager_t manager {backend_e::xrandr, run_command, read_env, std::make_shared<memory_persistence_t>()};
  EXPECT_EQ(manager.enumAvailableDevices().size(), static_cast<std::size_t>(connected));
  // Nothing was changed, so there is nothing to restore.
  EXPECT_EQ(manager.revertSettings(), RevertResult::Ok);
}

TEST(LinuxDisplaySettingsDesktop, SwitchesARealXrandrModeAndRestoresIt) {
  const auto text {run_command({"xrandr", "--query"})};
  if (!read_env("DISPLAY") || !text) {
    GTEST_SKIP() << "No X server with xrandr is available";
  }
  const auto outputs {parse_outputs(backend_e::xrandr, *text)};
  const auto output {std::find_if(outputs.begin(), outputs.end(), [](const output_t &candidate) {
    return candidate.connected && candidate.current_mode();
  })};
  if (output == outputs.end()) {
    GTEST_SKIP() << "No display with a current mode is available";
  }
  const auto original {*output->current_mode()};
  const auto target {std::find_if(output->modes.begin(), output->modes.end(), [&original](const display_mode_t &mode) {
    return mode.width != original.width || mode.height != original.height;
  })};
  if (target == output->modes.end()) {
    GTEST_SKIP() << "Display " << output->name << " has only one size";
  }

  /**
   * @brief Read the current mode of the tested display from the X server.
   * @return Current mode, if the display still has one.
   */
  const auto read_current {[name = output->name]() -> std::optional<display_mode_t> {
    const auto now {run_command({"xrandr", "--query"})};
    if (!now) {
      return std::nullopt;
    }
    for (const auto &candidate : parse_outputs(backend_e::xrandr, *now)) {
      if (candidate.name == name) {
        return candidate.current_mode();
      }
    }
    return std::nullopt;
  }};

  linux_settings_manager_t manager {backend_e::xrandr, run_command, read_env, std::make_shared<memory_persistence_t>()};
  auto config {request(target->width, target->height, target->refresh_rate)};
  config.m_device_id = output->name;
  ASSERT_EQ(manager.applySettings(config), ApplyResult::Ok);
  const auto changed {read_current()};
  ASSERT_TRUE(changed);
  EXPECT_EQ(changed->width, target->width);
  EXPECT_EQ(changed->height, target->height);

  ASSERT_EQ(manager.revertSettings(), RevertResult::Ok);
  const auto restored {read_current()};
  ASSERT_TRUE(restored);
  EXPECT_EQ(restored->width, original.width);
  EXPECT_EQ(restored->height, original.height);
}

#endif  // __linux__
