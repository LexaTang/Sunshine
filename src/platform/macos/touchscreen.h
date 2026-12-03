/**
 * @file src/platform/macos/touchscreen.h
 * @brief Per-client macOS touchscreen and single-pointer fallback.
 */
#pragma once

#include "src/platform/common.h"
#include "touch_report.h"

#include <memory>

namespace platf::virtualhid {
  struct input_context_t;
}

namespace platf::macos {
  namespace touch {
    class helper_t;
  }

  /**
   * @brief Check whether the signed helper can create a virtual digitizer.
   * @param display CoreGraphics ID of the selected display.
   * @return True when device creation and report submission succeeded.
   */
  bool touchscreen_available(std::uint32_t display);

  /** @brief Owns one client's touchscreen, contacts, and mouse fallback state. */
  class touchscreen_t {
  public:
    /** @brief Initialize the client state without starting a helper. */
    touchscreen_t();

    /** @brief Close the helper and free its virtual device. */
    ~touchscreen_t();

    /**
     * @brief Forward a normalized touch event to the target display.
     * @param mouse Shared libvirtualhid mouse context.
     * @param port Captured display geometry.
     * @param event Client touch event.
     */
    void update(virtualhid::input_context_t &mouse, const touch_port_t &port, const touch_input_t &event);

    /**
     * @brief Release all contacts and mouse buttons owned by this client.
     * @param mouse Shared libvirtualhid mouse context.
     */
    void reset(virtualhid::input_context_t &mouse);

  private:
    /**
     * @brief Map one finger to the system mouse when the HID device is unavailable.
     * @param mouse Shared libvirtualhid mouse context.
     * @param port Captured display geometry.
     * @param event Client touch event.
     * @param start Whether the event may begin a click.
     */
    void update_mouse(virtualhid::input_context_t &mouse, const touch_port_t &port, const touch_input_t &event, bool start);

    std::unique_ptr<touch::helper_t> helper;  ///< Child process and virtual HID device.
    touch::contacts_t contacts;  ///< Touch contacts currently tracked by Sunshine.
    std::optional<std::uint32_t> display;  ///< Display for which creation has been attempted.
    std::optional<std::uint32_t> mouse_pointer;  ///< Client pointer driving the fallback mouse.
  };
}  // namespace platf::macos
