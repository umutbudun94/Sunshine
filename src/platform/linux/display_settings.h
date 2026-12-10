/**
 * @file src/platform/linux/display_settings.h
 * @brief Declarations for matching the Linux desktop display mode to the streaming client.
 */
#pragma once

// standard includes
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// lib includes
#include <display_device/settings_manager_interface.h>
#include <display_device/settings_persistence_interface.h>

/**
 * @brief Linux display mode backends for the display device settings manager.
 */
namespace platf::display_settings {
  /**
   * @brief Desktop tool used to read and change display modes.
   */
  enum class backend_e {
    xrandr,  ///< X11 RandR command line tool.
    wlr_randr,  ///< wlroots output management tool (Sway, Hyprland, river, ...).
    kscreen_doctor  ///< KDE Plasma screen configuration tool.
  };

  /**
   * @brief One display mode reported by a backend.
   */
  struct display_mode_t {
    unsigned int width {};  ///< Width in pixels.
    unsigned int height {};  ///< Height in pixels.
    double refresh_rate {};  ///< Refresh rate in Hz.
    bool current {};  ///< The output currently uses this mode.
    bool preferred {};  ///< The output reports this mode as preferred.
    std::string id {};  ///< Backend-specific mode identifier, if the backend has one.
  };

  /**
   * @brief One display output reported by a backend.
   */
  struct output_t {
    std::string name;  ///< Connector name, for example `HDMI-A-1`.
    bool connected {};  ///< A display is attached to the connector.
    bool enabled {};  ///< The output is part of the desktop.
    bool primary {};  ///< The output is the primary display.
    std::vector<display_mode_t> modes;  ///< Modes the output supports.

    /**
     * @brief Find the mode the output currently uses.
     * @return The current mode, or nothing if the output is off.
     */
    [[nodiscard]] std::optional<display_mode_t> current_mode() const;
  };

  /**
   * @brief Runs a program and returns its standard output.
   *
   * The argument vector is passed to the program directly, without a shell.
   */
  using command_runner_t = std::function<std::optional<std::string>(const std::vector<std::string> &argv)>;

  /**
   * @brief Reads an environment variable.
   */
  using env_getter_t = std::function<std::optional<std::string>(std::string_view name)>;

  /**
   * @brief Name of a backend as used in the configuration file.
   * @param backend Backend to name.
   * @return Configuration name, for example `wlr-randr`.
   */
  [[nodiscard]] std::string_view backend_name(backend_e backend);

  /**
   * @brief Parse a backend name from the configuration file.
   * @param name Configuration value.
   * @return The backend, or nothing for `auto`, an empty value, or an unknown name.
   */
  [[nodiscard]] std::optional<backend_e> parse_backend_name(std::string_view name);

  /**
   * @brief Parse the output of `xrandr --query`.
   * @param text Program output.
   * @return Outputs with their modes.
   */
  [[nodiscard]] std::vector<output_t> parse_xrandr(std::string_view text);

  /**
   * @brief Parse the output of `wlr-randr`.
   * @param text Program output.
   * @return Outputs with their modes.
   */
  [[nodiscard]] std::vector<output_t> parse_wlr_randr(std::string_view text);

  /**
   * @brief Parse the output of `kscreen-doctor --outputs`.
   * @param text Program output, which may contain terminal color codes.
   * @return Outputs with their modes.
   */
  [[nodiscard]] std::vector<output_t> parse_kscreen_doctor(std::string_view text);

  /**
   * @brief Parse the query output of any backend.
   * @param backend Backend that produced the output.
   * @param text Program output.
   * @return Outputs with their modes.
   */
  [[nodiscard]] std::vector<output_t> parse_outputs(backend_e backend, std::string_view text);

  /**
   * @brief Command that lists the outputs and modes of a backend.
   * @param backend Backend to query.
   * @return Argument vector.
   */
  [[nodiscard]] std::vector<std::string> query_command(backend_e backend);

  /**
   * @brief Pick the supported mode that best matches a request.
   *
   * An exact resolution wins; among those the closest refresh rate wins. When the
   * output does not support the resolution, the mode with the closest aspect ratio,
   * then the closest pixel count, then the closest refresh rate is used.
   *
   * @param output Output to pick a mode for.
   * @param resolution Requested resolution, or nothing to keep the current one.
   * @param refresh_rate Requested refresh rate in Hz, or nothing to keep the current one.
   * @return The chosen mode, or nothing if the output has no modes.
   */
  [[nodiscard]] std::optional<display_mode_t> choose_mode(const output_t &output, const std::optional<display_device::Resolution> &resolution, std::optional<double> refresh_rate);

  /**
   * @brief Check that a connector name is safe to pass to a backend.
   * @param name Connector name.
   * @return True for a non-empty name of letters, digits, `-`, `_` and `.`.
   */
  [[nodiscard]] bool is_safe_output_name(std::string_view name);

  /**
   * @brief Command that switches an output to a mode.
   * @param backend Backend to use.
   * @param output Connector name.
   * @param mode Mode to switch to.
   * @return Argument vector, or nothing if the connector name is not safe.
   */
  [[nodiscard]] std::optional<std::vector<std::string>> set_mode_command(backend_e backend, const std::string &output, const display_mode_t &mode);

  /**
   * @brief Detect the backend for the running desktop session.
   * @param env Environment reader.
   * @param runner Program runner, used to check that `wlr-randr` is available.
   * @return The backend, or nothing if the desktop is not supported (for example GNOME on Wayland).
   */
  [[nodiscard]] std::optional<backend_e> detect_backend(const env_getter_t &env, const command_runner_t &runner);

  /**
   * @brief Run a program without a shell and return its standard output.
   * @param argv Program and arguments.
   * @return Standard output if the program exits with status 0, otherwise nothing.
   */
  [[nodiscard]] std::optional<std::string> run_command(const std::vector<std::string> &argv);

  /**
   * @brief Run a program without a shell and stop it if it does not finish in time.
   *
   * A desktop tool can hang, for example when its X server or D-Bus session is gone.
   * The program is killed when the timeout expires, so a stream start or revert never blocks forever.
   * Open file descriptors of Sunshine, such as network sockets, are not passed to the program.
   *
   * @param argv Program and arguments.
   * @param timeout Longest time to wait for the program.
   * @return Standard output if the program exits with status 0 in time, otherwise nothing.
   */
  [[nodiscard]] std::optional<std::string> run_command_with_timeout(const std::vector<std::string> &argv, std::chrono::milliseconds timeout);

  /**
   * @brief Longest time a display tool may run before it is stopped.
   */
  inline constexpr std::chrono::milliseconds COMMAND_TIMEOUT {10000};

  /**
   * @brief Read an environment variable of the Sunshine process.
   * @param name Variable name.
   * @return Its value, or nothing if it is not set.
   */
  [[nodiscard]] std::optional<std::string> read_env(std::string_view name);

  /**
   * @brief Convert a refresh rate to Hz.
   * @param value Refresh rate as a number or a fraction.
   * @return Refresh rate in Hz, or 0 for a fraction with a zero denominator.
   */
  [[nodiscard]] double to_hz(const display_device::FloatingPoint &value);

  /**
   * @brief Mode that an output had before Sunshine changed it.
   */
  struct saved_mode_t {
    backend_e backend {};  ///< Backend that changed the mode.
    std::string output;  ///< Connector name.
    display_mode_t mode;  ///< Original mode.
  };

  /**
   * @brief Serialize a saved mode for the persistence file.
   * @param saved Saved mode.
   * @return Bytes to store.
   */
  [[nodiscard]] std::vector<std::uint8_t> serialize_saved_mode(const saved_mode_t &saved);

  /**
   * @brief Read a saved mode back from the persistence file.
   * @param data Stored bytes.
   * @return The saved mode, or nothing if the data is not a valid record.
   */
  [[nodiscard]] std::optional<saved_mode_t> deserialize_saved_mode(const std::vector<std::uint8_t> &data);

  /**
   * @brief Display device settings manager for Linux desktops.
   *
   * Changes the resolution and refresh rate of one output with a desktop tool and
   * restores the original mode afterwards. The original mode is stored in the
   * persistence file first, so it is restored even after a crash.
   * HDR and topology changes are not supported and are ignored with a warning.
   */
  class linux_settings_manager_t: public display_device::SettingsManagerInterface {
  public:
    /**
     * @brief Create a settings manager.
     * @param backend Backend selected in the configuration, or nothing to detect it.
     * @param runner Program runner.
     * @param env Environment reader used for detection.
     * @param persistence Storage for the original mode.
     */
    linux_settings_manager_t(std::optional<backend_e> backend, command_runner_t runner, env_getter_t env, std::shared_ptr<display_device::SettingsPersistenceInterface> persistence);

    /**
     * @brief List the connected outputs.
     * @return Connected outputs with their current mode.
     */
    [[nodiscard]] display_device::EnumeratedDeviceList enumAvailableDevices() const override;

    /**
     * @brief Map a configured output name to a capture selector.
     *
     * On Linux the configured output name selects the capture source, so it is returned unchanged.
     *
     * @param device_id Configured output name.
     * @return The same name.
     */
    [[nodiscard]] std::string getDisplayName(const std::string &device_id) const override;

    /**
     * @brief Switch the selected output to the requested mode.
     * @param config Requested configuration.
     * @return Result of the change.
     */
    [[nodiscard]] ApplyResult applySettings(const display_device::SingleDisplayConfiguration &config) override;

    /**
     * @brief Restore the mode that was saved before the first change.
     * @return Result of the restore.
     */
    [[nodiscard]] RevertResult revertSettings() override;

    /**
     * @brief Forget the saved mode without restoring it.
     * @return True if the record was cleared.
     */
    [[nodiscard]] bool resetPersistence() override;

  private:
    /**
     * @brief Backend to use now: the configured one, or the detected one.
     * @return The backend, or nothing if none is available.
     */
    [[nodiscard]] std::optional<backend_e> resolve_backend() const;

    /**
     * @brief Query the outputs with a backend.
     * @param backend Backend to use.
     * @return Outputs, or nothing if the query failed.
     */
    [[nodiscard]] std::optional<std::vector<output_t>> query_outputs(backend_e backend) const;

    std::optional<backend_e> configured_backend;  ///< Backend from the configuration.
    command_runner_t runner;  ///< Program runner.
    env_getter_t env;  ///< Environment reader.
    std::shared_ptr<display_device::SettingsPersistenceInterface> persistence;  ///< Storage for the original mode.
  };

  /**
   * @brief Select the output a configuration refers to.
   *
   * An empty device ID selects the primary output (or the first enabled one), a
   * connector name selects that output, and a number selects the n-th connected
   * output, matching how Linux capture selects monitors by index.
   *
   * @param outputs Outputs reported by the backend.
   * @param device_id Device ID from the configuration.
   * @return Index into `outputs`, or nothing if no output matches.
   */
  [[nodiscard]] std::optional<std::size_t> select_output(const std::vector<output_t> &outputs, const std::string &device_id);
}  // namespace platf::display_settings
