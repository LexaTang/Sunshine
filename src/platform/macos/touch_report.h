/**
 * @file src/platform/macos/touch_report.h
 * @brief Wire format and per-client contact state for the macOS virtual touchscreen.
 */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace platf::macos::touch {
  constexpr int max_contacts = 10;  ///< Number of fingers in the HID report descriptor.
  constexpr int axis_max = 32767;  ///< Logical maximum for position and contact size.
  constexpr int helper_fd = 3;  ///< Inherited local stream socket.
  constexpr std::uint8_t confidence = 0x04;  ///< HID Confidence bit identifies a finger.
  constexpr std::uint8_t finger_down = confidence | 0x03;  ///< Confidence, In Range, and Tip Switch.

#pragma pack(push, 1)

  /** @brief Finger collection in a touchscreen input report. */
  struct contact_t {
    std::uint8_t flags {};  ///< Confidence, In Range, and Tip Switch.
    std::uint8_t id {};  ///< HID contact identifier.
    std::uint16_t x {};  ///< Horizontal position.
    std::uint16_t y {};  ///< Vertical position.
    std::uint16_t width {};  ///< Horizontal contact size.
    std::uint16_t height {};  ///< Vertical contact size.
  };

  /** @brief HID input report sent verbatim from Sunshine to the helper. */
  struct report_t {
    std::uint8_t id = 1;  ///< Input report ID.
    std::array<contact_t, max_contacts> contacts {};  ///< Packed finger collections.
    std::uint8_t count {};  ///< Number of populated collections, including lifts.
  };

#pragma pack(pop)

  static_assert(sizeof(report_t) == 102);

  /** @brief Reply to device initialization or report submission over the helper socket. */
  enum class reply_t : std::uint8_t {
    ok = 1,  ///< The operation succeeded.
    invalid_display,  ///< No active CoreGraphics display matches the request.
    device_failed,  ///< Virtual HID device creation or activation failed.
    report_failed,  ///< The report was invalid or rejected by the device.
  };

  /**
   * @brief Convert a normalized coordinate to the HID logical range.
   * @param value Normalized position or size.
   * @return Position or size in HID units.
   */
  inline std::uint16_t axis(float value) {
    if (!std::isfinite(value)) {
      return 0;
    }
    return static_cast<std::uint16_t>(std::lround(std::clamp(value, 0.0F, 1.0F) * axis_max));
  }

  /**
   * @brief Validate report fields before forwarding them to IOKit.
   * @param report Report received from the parent.
   * @return Whether the report matches the descriptor.
   */
  inline bool valid_report(const report_t &report) {
    if (report.id != 1 || report.count > max_contacts) {
      return false;
    }
    std::array<bool, max_contacts + 1> seen {};
    for (int i = 0; i < report.count; ++i) {
      const auto &contact = report.contacts[i];
      if (contact.id == 0 || contact.id > max_contacts || seen[contact.id] || (contact.flags != confidence && contact.flags != finger_down) || contact.x > axis_max || contact.y > axis_max || contact.width > axis_max || contact.height > axis_max) {
        return false;
      }
      seen[contact.id] = true;
    }
    return true;
  }

  /** @brief Maps client pointer IDs to stable, small HID contact IDs. */
  class contacts_t {
  public:
    /**
     * @brief Add or move a finger and build the resulting report.
     * @param pointer Client pointer ID.
     * @param down Whether this event begins a contact.
     * @param x Normalized horizontal position.
     * @param y Normalized vertical position.
     * @param width Normalized contact width.
     * @param height Normalized contact height.
     * @return The report, or no report if the contact is unknown or capacity was reached.
     */
    std::optional<report_t> update(std::uint32_t pointer, bool down, float x, float y, float width, float height) {
      auto slot = find(pointer);
      if (slot == slots.end() && down) {
        slot = std::ranges::find_if(slots, [](const auto &item) {
          return !item.pointer;
        });
      }
      if (slot == slots.end()) {
        return std::nullopt;
      }

      const auto id = static_cast<std::uint8_t>(slot - slots.begin() + 1);
      const auto minimum = axis(0.008F);
      slot->pointer = pointer;
      slot->contact = {finger_down, id, axis(x), axis(y), std::max(axis(width), minimum), std::max(axis(height), minimum)};
      return report();
    }

    /**
     * @brief Lift a specific finger or all fingers.
     * @param pointer Client pointer ID, or empty to lift all fingers.
     * @return A report with explicit lift records, or no report if no fingers were lifted.
     */
    std::optional<report_t> release(std::optional<std::uint32_t> pointer = std::nullopt) {
      report_t frame;
      for (auto &slot : slots) {
        if (slot.pointer && (!pointer || pointer == slot.pointer)) {
          slot.contact.flags = confidence;
          frame.contacts[frame.count++] = slot.contact;
          slot.pointer.reset();
        }
      }
      if (frame.count == 0) {
        return std::nullopt;
      }
      return report(frame);
    }

  private:
    /** @brief The active client pointer and its last HID contact record. */
    struct slot_t {
      std::optional<std::uint32_t> pointer;  ///< Empty when the slot is available.
      contact_t contact;  ///< Last reported contact data.
    };

    std::array<slot_t, max_contacts> slots {};  ///< Slots are indexed by HID ID minus one.

    /**
     * @brief Find a slot occupied by a client pointer.
     * @param pointer Client pointer ID.
     * @return The matching iterator, or end.
     */
    std::array<slot_t, max_contacts>::iterator find(std::uint32_t pointer) {
      return std::ranges::find_if(slots, [pointer](const auto &slot) {
        return slot.pointer == pointer;
      });
    }

    /**
     * @brief Append the remaining active contacts to a report.
     * @param frame Report containing any contacts that were lifted.
     * @return The completed frame.
     */
    report_t report(report_t frame = {}) const {
      for (const auto &slot : slots) {
        if (slot.pointer) {
          frame.contacts[frame.count++] = slot.contact;
        }
      }
      return frame;
    }
  };
}  // namespace platf::macos::touch
