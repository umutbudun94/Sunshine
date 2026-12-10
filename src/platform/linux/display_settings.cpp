/**
 * @file src/platform/linux/display_settings.cpp
 * @brief Definitions for matching the Linux desktop display mode to the streaming client.
 */
// header include
#include "display_settings.h"

// standard includes
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <locale>
#include <sstream>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>

// platform includes
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

// local includes
#include "src/logging.h"

/**
 * @brief Environment of the Sunshine process, passed on to the programs it starts.
 */
extern char **environ;

namespace platf::display_settings {
  using namespace std::literals;

  namespace {
    /**
     * @brief Header of a persistence record, followed by a format version.
     */
    constexpr std::string_view SAVED_MODE_MAGIC {"sunshine-linux-display-mode 1"};

    /**
     * @brief Remove terminal color codes such as `ESC[1;32m`.
     * @param text Text that may contain color codes.
     * @return Text without color codes.
     */
    std::string strip_ansi(std::string_view text) {
      std::string result;
      result.reserve(text.size());
      for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\x1b' && i + 1 < text.size() && text[i + 1] == '[') {
          i += 2;
          while (i < text.size() && !(text[i] >= '@' && text[i] <= '~')) {
            ++i;
          }
          continue;
        }
        result.push_back(text[i]);
      }
      return result;
    }

    /**
     * @brief Split text into lines.
     * @param text Text to split.
     * @return Lines without line endings.
     */
    std::vector<std::string_view> split_lines(std::string_view text) {
      std::vector<std::string_view> lines;
      while (!text.empty()) {
        const auto end {text.find('\n')};
        auto line {text.substr(0, end)};
        if (!line.empty() && line.back() == '\r') {
          line.remove_suffix(1);
        }
        lines.push_back(line);
        if (end == std::string_view::npos) {
          break;
        }
        text.remove_prefix(end + 1);
      }
      return lines;
    }

    /**
     * @brief Split text at whitespace.
     * @param text Text to split.
     * @return Non-empty words.
     */
    std::vector<std::string_view> split_words(std::string_view text) {
      std::vector<std::string_view> words;
      std::size_t pos {0};
      while (pos < text.size()) {
        while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) {
          ++pos;
        }
        const auto start {pos};
        while (pos < text.size() && !std::isspace(static_cast<unsigned char>(text[pos]))) {
          ++pos;
        }
        if (pos > start) {
          words.push_back(text.substr(start, pos - start));
        }
      }
      return words;
    }

    /**
     * @brief Parse an unsigned decimal number that fills the whole text.
     * @param text Digits.
     * @return The number, or nothing if the text is not a number.
     */
    std::optional<unsigned int> parse_uint(std::string_view text) {
      if (text.empty() || text.size() > 9 || !std::all_of(text.begin(), text.end(), [](char c) {
            return c >= '0' && c <= '9';
          })) {
        return std::nullopt;
      }
      unsigned int value {0};
      for (const char c : text) {
        value = value * 10 + static_cast<unsigned int>(c - '0');
      }
      return value;
    }

    /**
     * @brief Parse a positive decimal number such as `59.94` that fills the whole text.
     * @param text Number text.
     * @return The number, or nothing if the text is not a positive number.
     */
    std::optional<double> parse_positive_double(std::string_view text) {
      if (text.empty() || !std::all_of(text.begin(), text.end(), [](char c) {
            return (c >= '0' && c <= '9') || c == '.';
          })) {
        return std::nullopt;
      }
      const std::string copy {text};
      char *end {nullptr};
      const double value {std::strtod(copy.c_str(), &end)};
      if (end != copy.c_str() + copy.size() || !(value > 0.0)) {
        return std::nullopt;
      }
      return value;
    }

    /**
     * @brief Parse a `WIDTHxHEIGHT` resolution.
     * @param text Resolution text.
     * @return Width and height, or nothing if the text is not a resolution.
     */
    std::optional<std::pair<unsigned int, unsigned int>> parse_size(std::string_view text) {
      const auto x {text.find('x')};
      if (x == std::string_view::npos) {
        return std::nullopt;
      }
      const auto width {parse_uint(text.substr(0, x))};
      const auto height {parse_uint(text.substr(x + 1))};
      if (!width || !height || *width == 0 || *height == 0) {
        return std::nullopt;
      }
      return std::make_pair(*width, *height);
    }

    /**
     * @brief Format a refresh rate with a fixed number of decimals.
     * @param value Refresh rate in Hz.
     * @param decimals Number of decimals.
     * @return Formatted number.
     */
    std::string format_rate(double value, int decimals) {
      std::ostringstream stream;
      stream.imbue(std::locale::classic());
      stream.setf(std::ios::fixed);
      stream.precision(decimals);
      stream << value;
      return stream.str();
    }

    /**
     * @brief Check whether a word appears in a colon-separated desktop list such as `KDE:Plasma`.
     * @param list Value of `XDG_CURRENT_DESKTOP`.
     * @param word Desktop name.
     * @return True if the list contains the name, ignoring case.
     */
    bool desktop_list_contains(std::string_view list, std::string_view word) {
      while (!list.empty()) {
        const auto end {list.find(':')};
        const auto item {list.substr(0, end)};
        if (item.size() == word.size() && std::equal(item.begin(), item.end(), word.begin(), [](char a, char b) {
              return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
            })) {
          return true;
        }
        if (end == std::string_view::npos) {
          break;
        }
        list.remove_prefix(end + 1);
      }
      return false;
    }
  }  // namespace

  std::optional<display_mode_t> output_t::current_mode() const {
    const auto it {std::find_if(modes.begin(), modes.end(), [](const display_mode_t &mode) {
      return mode.current;
    })};
    if (it == modes.end()) {
      return std::nullopt;
    }
    return *it;
  }

  std::string_view backend_name(const backend_e backend) {
    switch (backend) {
      case backend_e::xrandr:
        return "xrandr"sv;
      case backend_e::wlr_randr:
        return "wlr-randr"sv;
      case backend_e::kscreen_doctor:
        return "kscreen-doctor"sv;
    }
    return "unknown"sv;
  }

  std::optional<backend_e> parse_backend_name(const std::string_view name) {
    if (name == "xrandr"sv) {
      return backend_e::xrandr;
    }
    if (name == "wlr-randr"sv) {
      return backend_e::wlr_randr;
    }
    if (name == "kscreen-doctor"sv) {
      return backend_e::kscreen_doctor;
    }
    return std::nullopt;
  }

  std::vector<output_t> parse_xrandr(const std::string_view text) {
    std::vector<output_t> outputs;
    for (const auto line : split_lines(text)) {
      const auto words {split_words(line)};
      if (words.empty() || words.front() == "Screen"sv) {
        continue;
      }

      const bool indented {std::isspace(static_cast<unsigned char>(line.front())) != 0};
      if (!indented) {
        if (words.size() < 2 || (words[1] != "connected"sv && words[1] != "disconnected"sv)) {
          continue;
        }
        output_t output;
        output.name = std::string {words[0]};
        output.connected = words[1] == "connected"sv;
        output.primary = words.size() > 2 && words[2] == "primary"sv;
        outputs.push_back(std::move(output));
        continue;
      }

      if (outputs.empty()) {
        continue;
      }
      // Interlaced modes such as "1920x1080i" are not usable for streaming.
      const auto size {parse_size(words[0])};
      if (!size) {
        continue;
      }
      for (std::size_t i = 1; i < words.size(); ++i) {
        auto rate_text {words[i]};
        bool current {false};
        bool preferred {false};
        while (!rate_text.empty() && (rate_text.back() == '*' || rate_text.back() == '+')) {
          current = current || rate_text.back() == '*';
          preferred = preferred || rate_text.back() == '+';
          rate_text.remove_suffix(1);
        }
        // A lone "+" after a space marks the preferred mode of the previous rate.
        if (rate_text.empty()) {
          if (preferred && !outputs.back().modes.empty()) {
            outputs.back().modes.back().preferred = true;
          }
          continue;
        }
        const auto rate {parse_positive_double(rate_text)};
        if (!rate) {
          continue;
        }
        outputs.back().modes.push_back({size->first, size->second, *rate, current, preferred, {}});
      }
    }

    for (auto &output : outputs) {
      output.enabled = output.current_mode().has_value();
    }
    return outputs;
  }

  std::vector<output_t> parse_wlr_randr(const std::string_view text) {
    std::vector<output_t> outputs;
    bool in_modes {false};
    for (const auto line : split_lines(text)) {
      const auto words {split_words(line)};
      if (words.empty()) {
        continue;
      }

      if (!std::isspace(static_cast<unsigned char>(line.front()))) {
        output_t output;
        output.name = std::string {words[0]};
        output.connected = true;
        outputs.push_back(std::move(output));
        in_modes = false;
        continue;
      }
      if (outputs.empty()) {
        continue;
      }

      if (words[0] == "Enabled:"sv) {
        outputs.back().enabled = words.size() > 1 && words[1] == "yes"sv;
        in_modes = false;
        continue;
      }
      if (words[0] == "Modes:"sv) {
        in_modes = true;
        continue;
      }
      if (!in_modes) {
        continue;
      }

      // "1920x1080 px, 60.000000 Hz (preferred, current)"
      const auto size {parse_size(words[0])};
      if (!size || words.size() < 4 || words[1] != "px,"sv || words[3] != "Hz"sv) {
        in_modes = false;
        continue;
      }
      const auto rate {parse_positive_double(words[2])};
      if (!rate) {
        continue;
      }
      const bool current {line.find("current") != std::string_view::npos};
      const bool preferred {line.find("preferred") != std::string_view::npos};
      outputs.back().modes.push_back({size->first, size->second, *rate, current, preferred, {}});
    }
    return outputs;
  }

  std::vector<output_t> parse_kscreen_doctor(const std::string_view text) {
    const auto clean {strip_ansi(text)};
    std::vector<output_t> outputs;
    const auto words {split_words(clean)};
    for (std::size_t i = 0; i < words.size(); ++i) {
      if (words[i] == "Output:"sv) {
        if (i + 2 >= words.size()) {
          break;
        }
        output_t output;
        output.name = std::string {words[i + 2]};
        outputs.push_back(std::move(output));
        i += 2;
        continue;
      }
      if (outputs.empty()) {
        continue;
      }
      auto &output {outputs.back()};
      if (words[i] == "enabled"sv) {
        output.enabled = true;
      } else if (words[i] == "disabled"sv) {
        output.enabled = false;
      } else if (words[i] == "connected"sv) {
        output.connected = true;
      } else if (words[i] == "disconnected"sv) {
        output.connected = false;
      } else if (words[i] == "priority"sv && i + 1 < words.size()) {
        output.primary = words[i + 1] == "1"sv;
      } else if (words[i] == "primary"sv) {
        output.primary = true;
      } else {
        // Mode entries look like "1:2560x1440@165*!" where "*" is current and "!" preferred.
        const auto word {words[i]};
        const auto colon {word.find(':')};
        const auto at {word.find('@')};
        if (colon == std::string_view::npos || at == std::string_view::npos || at < colon) {
          continue;
        }
        const auto size {parse_size(word.substr(colon + 1, at - colon - 1))};
        auto rate_text {word.substr(at + 1)};
        bool current {false};
        bool preferred {false};
        while (!rate_text.empty() && (rate_text.back() == '*' || rate_text.back() == '!')) {
          current = current || rate_text.back() == '*';
          preferred = preferred || rate_text.back() == '!';
          rate_text.remove_suffix(1);
        }
        const auto rate {parse_positive_double(rate_text)};
        const auto id {word.substr(0, colon)};
        if (!size || !rate || id.empty()) {
          continue;
        }
        output.modes.push_back({size->first, size->second, *rate, current, preferred, std::string {id}});
      }
    }
    return outputs;
  }

  std::vector<output_t> parse_outputs(const backend_e backend, const std::string_view text) {
    switch (backend) {
      case backend_e::xrandr:
        return parse_xrandr(text);
      case backend_e::wlr_randr:
        return parse_wlr_randr(text);
      case backend_e::kscreen_doctor:
        return parse_kscreen_doctor(text);
    }
    return {};
  }

  std::vector<std::string> query_command(const backend_e backend) {
    switch (backend) {
      case backend_e::xrandr:
        return {"xrandr", "--query"};
      case backend_e::wlr_randr:
        return {"wlr-randr"};
      case backend_e::kscreen_doctor:
        return {"kscreen-doctor", "--outputs"};
    }
    return {};
  }

  std::optional<display_mode_t> choose_mode(const output_t &output, const std::optional<display_device::Resolution> &resolution, std::optional<double> refresh_rate) {
    if (output.modes.empty()) {
      return std::nullopt;
    }

    const auto current {output.current_mode()};
    unsigned int width {resolution ? resolution->m_width : current ? current->width :
                                                                     0};
    unsigned int height {resolution ? resolution->m_height : current ? current->height :
                                                                       0};
    if (width == 0 || height == 0) {
      const auto preferred {std::find_if(output.modes.begin(), output.modes.end(), [](const display_mode_t &mode) {
        return mode.preferred;
      })};
      const auto &fallback {preferred != output.modes.end() ? *preferred : output.modes.front()};
      width = fallback.width;
      height = fallback.height;
    }
    const double fps {refresh_rate ? *refresh_rate : current ? current->refresh_rate :
                                                               60.0};

    const auto rate_distance {[fps](const display_mode_t &mode) {
      return std::abs(mode.refresh_rate - fps);
    }};

    const display_mode_t *best {nullptr};
    for (const auto &mode : output.modes) {
      if (mode.width != width || mode.height != height) {
        continue;
      }
      // Ties go to the higher refresh rate, so a 60 FPS request picks 61 Hz over 59 Hz.
      if (!best || rate_distance(mode) < rate_distance(*best) || (rate_distance(mode) == rate_distance(*best) && mode.refresh_rate > best->refresh_rate)) {
        best = &mode;
      }
    }
    if (best) {
      return *best;
    }

    const double target_aspect {static_cast<double>(width) / height};
    const double target_area {static_cast<double>(width) * height};
    const auto score {[&](const display_mode_t &mode) {
      const double aspect {static_cast<double>(mode.width) / mode.height};
      const double aspect_error {std::abs(aspect - target_aspect) / target_aspect};
      const double area_error {std::abs(static_cast<double>(mode.width) * mode.height - target_area) / target_area};
      return std::make_tuple(std::round(aspect_error * 100.0), area_error, rate_distance(mode), -mode.refresh_rate);
    }};
    for (const auto &mode : output.modes) {
      if (!best || score(mode) < score(*best)) {
        best = &mode;
      }
    }
    return *best;
  }

  bool is_safe_output_name(const std::string_view name) {
    return !name.empty() && name.size() <= 64 && name.front() != '-' && std::all_of(name.begin(), name.end(), [](char c) {
      return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.';
    });
  }

  std::optional<std::vector<std::string>> set_mode_command(const backend_e backend, const std::string &output, const display_mode_t &mode) {
    if (!is_safe_output_name(output)) {
      return std::nullopt;
    }
    const auto size {std::to_string(mode.width) + "x" + std::to_string(mode.height)};
    switch (backend) {
      case backend_e::xrandr:
        return std::vector<std::string> {"xrandr", "--output", output, "--mode", size, "--rate", format_rate(mode.refresh_rate, 2)};
      case backend_e::wlr_randr:
        return std::vector<std::string> {"wlr-randr", "--output", output, "--mode", size + "@" + format_rate(mode.refresh_rate, 3) + "Hz"};
      case backend_e::kscreen_doctor:
        // The mode ID selects the exact mode, including fractional refresh rates.
        if (!mode.id.empty() && is_safe_output_name(mode.id)) {
          return std::vector<std::string> {"kscreen-doctor", "output." + output + ".mode." + mode.id};
        }
        return std::vector<std::string> {"kscreen-doctor", "output." + output + ".mode." + size + "@" + std::to_string(static_cast<int>(std::lround(mode.refresh_rate)))};
    }
    return std::nullopt;
  }

  std::optional<backend_e> detect_backend(const env_getter_t &env, const command_runner_t &runner) {
    const auto desktop {env("XDG_CURRENT_DESKTOP")};
    if (desktop && desktop_list_contains(*desktop, "KDE")) {
      return backend_e::kscreen_doctor;
    }

    const auto wayland {env("WAYLAND_DISPLAY")};
    if (wayland && !wayland->empty()) {
      // wlr-randr only works on compositors with the wlr output management protocol.
      if (runner({"wlr-randr"})) {
        return backend_e::wlr_randr;
      }
      return std::nullopt;
    }

    const auto display {env("DISPLAY")};
    if (display && !display->empty()) {
      return backend_e::xrandr;
    }
    return std::nullopt;
  }

  std::optional<std::string> run_command(const std::vector<std::string> &argv) {
    return run_command_with_timeout(argv, COMMAND_TIMEOUT);
  }

  std::optional<std::string> run_command_with_timeout(const std::vector<std::string> &argv, const std::chrono::milliseconds timeout) {
    if (argv.empty()) {
      return std::nullopt;
    }

    int pipe_fds[2];
    if (pipe2(pipe_fds, O_CLOEXEC) != 0) {
      return std::nullopt;
    }

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, pipe_fds[1], STDOUT_FILENO);
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 34))
    // Do not pass Sunshine's sockets and files on to the display tool.
    posix_spawn_file_actions_addclosefrom_np(&actions, STDERR_FILENO + 1);
#endif

    std::vector<char *> args;
    args.reserve(argv.size() + 1);
    for (const auto &arg : argv) {
      args.push_back(const_cast<char *>(arg.c_str()));
    }
    args.push_back(nullptr);

    // Start the tool in its own process group, so a timeout also stops anything it started.
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&attributes, 0);

    pid_t pid {};
    const int spawn_result {posix_spawnp(&pid, args.front(), &actions, &attributes, args.data(), environ)};
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attributes);
    close(pipe_fds[1]);
    if (spawn_result != 0) {
      close(pipe_fds[0]);
      return std::nullopt;
    }

    const auto deadline {std::chrono::steady_clock::now() + timeout};
    bool timed_out {false};
    int status {0};
    bool exited {false};
    std::string output;
    char buffer[4096];
    // Read until the output closes. A program it started in the background can keep the output open after the
    // tool itself has exited, so the tool's exit is checked between short waits as well.
    while (true) {
      const auto left {std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now())};
      if (left.count() <= 0) {
        timed_out = true;
        break;
      }
      pollfd poll_fd {pipe_fds[0], POLLIN, 0};
      const int ready {poll(&poll_fd, 1, static_cast<int>(std::min<std::int64_t>(left.count(), 50)))};
      if (ready < 0) {
        if (errno == EINTR) {
          continue;
        }
        break;
      }
      if (ready == 0) {
        if (waitpid(pid, &status, WNOHANG) == pid) {
          exited = true;
          break;
        }
        continue;
      }
      const auto count {read(pipe_fds[0], buffer, sizeof(buffer))};
      if (count > 0) {
        output.append(buffer, static_cast<std::size_t>(count));
      } else if (count == 0 || errno != EINTR) {
        break;
      }
    }
    close(pipe_fds[0]);

    // The tool can close its output and keep running, so the deadline also covers the wait for it to exit.
    while (!timed_out && !exited) {
      const pid_t waited {waitpid(pid, &status, WNOHANG)};
      if (waited == pid) {
        exited = true;
        break;
      }
      if (waited < 0 && errno != EINTR) {
        return std::nullopt;
      }
      if (std::chrono::steady_clock::now() >= deadline) {
        timed_out = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds {5});
    }

    if (timed_out) {
      kill(-pid, SIGKILL);
      BOOST_LOG(warning) << "Stopped "sv << argv.front() << " because it did not finish within "sv << timeout.count() << " ms."sv;
    }
    while (!exited && waitpid(pid, &status, 0) < 0) {
      if (errno != EINTR) {
        return std::nullopt;
      }
    }
    if (timed_out || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
      return std::nullopt;
    }
    return output;
  }

  std::optional<std::string> read_env(const std::string_view name) {
    const std::string key {name};
    if (const char *value {std::getenv(key.c_str())}; value) {
      return std::string {value};
    }
    return std::nullopt;
  }

  double to_hz(const display_device::FloatingPoint &value) {
    if (const auto *number {std::get_if<double>(&value)}; number) {
      return *number;
    }
    const auto &rational {std::get<display_device::Rational>(value)};
    if (rational.m_denominator == 0) {
      return 0.0;
    }
    return static_cast<double>(rational.m_numerator) / rational.m_denominator;
  }

  std::vector<std::uint8_t> serialize_saved_mode(const saved_mode_t &saved) {
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    stream << SAVED_MODE_MAGIC << '\n'
           << backend_name(saved.backend) << '\n'
           << saved.output << '\n'
           << saved.mode.width << ' ' << saved.mode.height << ' ' << format_rate(saved.mode.refresh_rate, 6) << '\n'
           << saved.mode.id << '\n';
    const auto text {stream.str()};
    return {text.begin(), text.end()};
  }

  std::optional<saved_mode_t> deserialize_saved_mode(const std::vector<std::uint8_t> &data) {
    const std::string text {data.begin(), data.end()};
    const auto lines {split_lines(text)};
    if (lines.size() < 4 || lines[0] != SAVED_MODE_MAGIC) {
      return std::nullopt;
    }
    const auto backend {parse_backend_name(lines[1])};
    const auto mode_words {split_words(lines[3])};
    if (!backend || !is_safe_output_name(lines[2]) || mode_words.size() != 3) {
      return std::nullopt;
    }
    const auto width {parse_uint(mode_words[0])};
    const auto height {parse_uint(mode_words[1])};
    const auto rate {parse_positive_double(mode_words[2])};
    if (!width || !height || !rate || *width == 0 || *height == 0) {
      return std::nullopt;
    }
    saved_mode_t saved {*backend, std::string {lines[2]}, {*width, *height, *rate, true, false, {}}};
    if (lines.size() > 4) {
      saved.mode.id = std::string {lines[4]};
    }
    return saved;
  }

  std::optional<std::size_t> select_output(const std::vector<output_t> &outputs, const std::string &device_id) {
    if (device_id.empty()) {
      for (std::size_t i = 0; i < outputs.size(); ++i) {
        if (outputs[i].connected && outputs[i].enabled && outputs[i].primary) {
          return i;
        }
      }
      for (std::size_t i = 0; i < outputs.size(); ++i) {
        if (outputs[i].connected && outputs[i].enabled) {
          return i;
        }
      }
      return std::nullopt;
    }

    for (std::size_t i = 0; i < outputs.size(); ++i) {
      if (outputs[i].connected && outputs[i].name == device_id) {
        return i;
      }
    }

    if (const auto index {parse_uint(device_id)}; index) {
      std::size_t seen {0};
      for (std::size_t i = 0; i < outputs.size(); ++i) {
        if (!outputs[i].connected) {
          continue;
        }
        if (seen == *index) {
          return i;
        }
        ++seen;
      }
    }
    return std::nullopt;
  }

  linux_settings_manager_t::linux_settings_manager_t(std::optional<backend_e> backend, command_runner_t runner, env_getter_t env, std::shared_ptr<display_device::SettingsPersistenceInterface> persistence):
      configured_backend {backend},
      runner {std::move(runner)},
      env {std::move(env)},
      persistence {std::move(persistence)} {
  }

  std::optional<backend_e> linux_settings_manager_t::resolve_backend() const {
    if (configured_backend) {
      return configured_backend;
    }
    return detect_backend(env, runner);
  }

  std::optional<std::vector<output_t>> linux_settings_manager_t::query_outputs(const backend_e backend) const {
    const auto text {runner(query_command(backend))};
    if (!text) {
      BOOST_LOG(warning) << "Could not list displays with "sv << backend_name(backend) << '.';
      return std::nullopt;
    }
    return parse_outputs(backend, *text);
  }

  display_device::EnumeratedDeviceList linux_settings_manager_t::enumAvailableDevices() const {
    display_device::EnumeratedDeviceList devices;
    const auto backend {resolve_backend()};
    if (!backend) {
      return devices;
    }
    const auto outputs {query_outputs(*backend)};
    if (!outputs) {
      return devices;
    }
    for (const auto &output : *outputs) {
      if (!output.connected) {
        continue;
      }
      display_device::EnumeratedDevice device;
      device.m_device_id = output.name;
      device.m_display_name = output.name;
      device.m_friendly_name = output.name;
      if (const auto mode {output.current_mode()}; mode) {
        device.m_info = display_device::EnumeratedDevice::Info {
          .m_resolution = {mode->width, mode->height},
          .m_resolution_scale = 1.0,
          .m_refresh_rate = mode->refresh_rate,
          .m_primary = output.primary,
          .m_origin_point = {},
          .m_hdr_state = std::nullopt
        };
      }
      devices.push_back(std::move(device));
    }
    return devices;
  }

  std::string linux_settings_manager_t::getDisplayName(const std::string &device_id) const {
    return device_id;
  }

  display_device::SettingsManagerInterface::ApplyResult linux_settings_manager_t::applySettings(const display_device::SingleDisplayConfiguration &config) {
    if (config.m_hdr_state) {
      BOOST_LOG(warning) << "Changing the HDR state is not supported on Linux; it is left unchanged."sv;
    }
    if (config.m_device_prep != display_device::SingleDisplayConfiguration::DevicePreparation::VerifyOnly) {
      BOOST_LOG(warning) << "Turning displays on or off and changing the primary display are not supported on Linux; only the display mode is changed."sv;
    }

    const auto backend {resolve_backend()};
    if (!backend) {
      if (const auto desktop {env("XDG_CURRENT_DESKTOP")}; desktop && desktop->find("GNOME") != std::string::npos) {
        BOOST_LOG(error) << "Changing the display mode is not supported on GNOME on Wayland, which has no built-in command-line display tool. "sv
                         << "Use a prep command with a third-party tool such as displayconfig-mutter, or GNOME on X11, which works with xrandr."sv;
      } else {
        BOOST_LOG(error) << "No supported display tool was found. Install xrandr (X11), wlr-randr (wlroots) or kscreen-doctor (KDE Plasma), or set dd_linux_backend. "sv
                         << "If Sunshine runs as a service, make sure it can see DISPLAY or WAYLAND_DISPLAY and XDG_CURRENT_DESKTOP."sv;
      }
      return ApplyResult::DisplayModePrepFailed;
    }

    const auto outputs {query_outputs(*backend)};
    if (!outputs) {
      return ApplyResult::ApiTemporarilyUnavailable;
    }
    const auto index {select_output(*outputs, config.m_device_id)};
    if (!index) {
      BOOST_LOG(error) << "Display \""sv << config.m_device_id << "\" was not found."sv;
      return ApplyResult::DevicePrepFailed;
    }
    const auto &output {(*outputs)[*index]};
    const auto current {output.current_mode()};
    if (!current) {
      BOOST_LOG(error) << "Display "sv << output.name << " is turned off; it is not changed."sv;
      return ApplyResult::DevicePrepFailed;
    }
    if (!config.m_resolution && !config.m_refresh_rate) {
      return ApplyResult::Ok;
    }

    std::optional<double> fps;
    if (config.m_refresh_rate) {
      fps = to_hz(*config.m_refresh_rate);
    }
    const auto mode {choose_mode(output, config.m_resolution, fps)};
    if (!mode) {
      BOOST_LOG(error) << "Display "sv << output.name << " reports no modes."sv;
      return ApplyResult::DisplayModePrepFailed;
    }
    if (config.m_resolution && (mode->width != config.m_resolution->m_width || mode->height != config.m_resolution->m_height)) {
      BOOST_LOG(warning) << "Display "sv << output.name << " does not support "sv << config.m_resolution->m_width << 'x' << config.m_resolution->m_height
                         << "; using the closest mode "sv << mode->width << 'x' << mode->height << " instead."sv;
    }
    if (mode->width == current->width && mode->height == current->height && std::abs(mode->refresh_rate - current->refresh_rate) < 0.01) {
      return ApplyResult::Ok;
    }

    // Keep the mode from before the first change, so repeated changes still restore the user's own mode.
    // A record for another display is restored first, so no display is left in a changed mode.
    const auto stored {persistence->load()};
    std::optional<saved_mode_t> saved;
    if (stored && !stored->empty()) {
      saved = deserialize_saved_mode(*stored);
    }
    // A record that cannot be restored any more would block every later change: its display is unplugged or gone,
    // or it was made with another display tool (for example on X11 before a switch to Wayland).
    if (saved) {
      const bool output_connected {std::any_of(outputs->begin(), outputs->end(), [&saved](const output_t &other) {
        return other.connected && other.name == saved->output;
      })};
      if (saved->backend != *backend || !output_connected) {
        BOOST_LOG(warning) << "Dropping the saved mode of "sv << saved->output << " because that display is no longer available with "sv << backend_name(*backend) << '.';
        if (!persistence->clear()) {
          return ApplyResult::PersistenceSaveFailed;
        }
        saved.reset();
      }
    }
    if (saved && saved->output != output.name) {
      if (revertSettings() != RevertResult::Ok) {
        BOOST_LOG(error) << "Could not restore "sv << saved->output << " before changing "sv << output.name << '.';
        return ApplyResult::DisplayModePrepFailed;
      }
      saved.reset();
    }
    if (!saved) {
      if (!persistence->store(serialize_saved_mode({*backend, output.name, *current}))) {
        return ApplyResult::PersistenceSaveFailed;
      }
    }

    const auto command {set_mode_command(*backend, output.name, *mode)};
    if (!command || !runner(*command)) {
      BOOST_LOG(error) << "Could not switch "sv << output.name << " to "sv << mode->width << 'x' << mode->height << '@' << mode->refresh_rate << " Hz."sv;
      return ApplyResult::DisplayModePrepFailed;
    }
    BOOST_LOG(info) << "Switched "sv << output.name << " to "sv << mode->width << 'x' << mode->height << '@' << mode->refresh_rate << " Hz with "sv << backend_name(*backend) << '.';
    return ApplyResult::Ok;
  }

  display_device::SettingsManagerInterface::RevertResult linux_settings_manager_t::revertSettings() {
    const auto stored {persistence->load()};
    if (!stored || stored->empty()) {
      return RevertResult::Ok;
    }
    const auto saved {deserialize_saved_mode(*stored)};
    if (!saved) {
      BOOST_LOG(warning) << "Ignoring an unreadable saved display mode."sv;
      return persistence->clear() ? RevertResult::Ok : RevertResult::PersistenceSaveFailed;
    }

    const auto command {set_mode_command(saved->backend, saved->output, saved->mode)};
    if (!command || !runner(*command)) {
      BOOST_LOG(warning) << "Could not restore "sv << saved->output << " to "sv << saved->mode.width << 'x' << saved->mode.height << '@' << saved->mode.refresh_rate << " Hz yet."sv;
      return RevertResult::RevertingDisplayModesFailed;
    }
    BOOST_LOG(info) << "Restored "sv << saved->output << " to "sv << saved->mode.width << 'x' << saved->mode.height << '@' << saved->mode.refresh_rate << " Hz."sv;
    return persistence->clear() ? RevertResult::Ok : RevertResult::PersistenceSaveFailed;
  }

  bool linux_settings_manager_t::resetPersistence() {
    return persistence->clear();
  }
}  // namespace platf::display_settings
