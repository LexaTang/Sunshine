/**
 * @file src/platform/macos/touch_helper.mm
 * @brief Owns a display-bound IOHIDUserDevice for one Sunshine client.
 *
 * HID report layout and display association adapted from MattBrookPro's
 * GPL-3.0 implementation in Apollo PR #1624 (b65ccb36fe21c).
 */

// platform includes
#import <ApplicationServices/ApplicationServices.h>
#import <Foundation/Foundation.h>
#import <IOKit/hid/IOHIDKeys.h>
#import <IOKit/hidsystem/IOHIDUserDevice.h>
#include <mach/mach_time.h>
#include <sys/un.h>
#include <unistd.h>

// standard includes
#include <algorithm>
#include <chrono>
#include <iterator>
#include <thread>
#include <vector>

// local includes
#include "touch_ipc.h"
#include "touch_report.h"

namespace tp = platf::macos::touch;
using namespace std::chrono_literals;

namespace {
  using tp::max_contacts;

  /**
   * @brief Append a little-endian 16-bit HID short item.
   * @param d Descriptor being built.
   * @param tag HID item tag.
   * @param v Item data.
   */
  void append_short_item(std::vector<uint8_t> &d, uint8_t tag, int v) {
    d.push_back(tag);
    d.push_back(v & 0xff);
    d.push_back((v >> 8) & 0xff);
  }

  /**
   * @brief Build a touchscreen descriptor with a contact count feature and parallel finger collections.
   * @param width_mm Physical display width.
   * @param height_mm Physical display height.
   * @return HID report descriptor.
   */
  NSData *make_descriptor(int width_mm, int height_mm) {
    std::vector<uint8_t> d {0x05, 0x0D, 0x09, 0x04, 0xA1, 0x01, 0x85, 0x01};
    for (int i = 0; i < max_contacts; i++) {
      const uint8_t head[] = {
        0x09,
        0x22,
        0xA1,
        0x02,  // Finger, logical collection
        0x09,
        0x42,
        0x15,
        0x00,
        0x25,
        0x01,
        0x75,
        0x01,
        0x95,
        0x01,
        0x81,
        0x02,  // Tip Switch
        0x09,
        0x32,
        0x81,
        0x02,  // In Range
        // Confidence: without it the HID driver marks each contact a hand rather than a finger, and the
        // Dock (unlike AppKit) ignores every contact that is not a finger
        0x09,
        0x47,
        0x81,
        0x02,
        0x95,
        0x05,
        0x81,
        0x03,  // padding
        0x75,
        0x08,
        0x95,
        0x01,
        0x09,
        0x51,
        0x25,
        0x7F,
        0x81,
        0x02,  // Contact Identifier
        0x05,
        0x01,
        0x26,
        0xFF,
        0x7F,
        0x75,
        0x10,
        0x55,
        0x0E,
        0x65,
        0x11,
        0x35,
        0x00,  // 0..32767, units of 0.1 mm
      };
      d.insert(d.end(), std::begin(head), std::end(head));
      d.insert(d.end(), {0x09, 0x30});  // X
      append_short_item(d, 0x46, width_mm * 10);
      d.insert(d.end(), {0x81, 0x02, 0x09, 0x31});  // Y
      append_short_item(d, 0x46, height_mm * 10);
      d.insert(d.end(), {0x81, 0x02, 0x05, 0x0D, 0x09, 0x48});  // Width
      append_short_item(d, 0x46, width_mm * 10);
      d.insert(d.end(), {0x81, 0x02, 0x09, 0x49});  // Height
      append_short_item(d, 0x46, height_mm * 10);
      d.insert(d.end(), {0x81, 0x02, 0xC0});
    }
    const uint8_t tail[] = {
      0x55,
      0x00,
      0x65,
      0x00,
      0x35,
      0x00,
      0x45,
      0x00,
      0x05,
      0x0D,
      0x09,
      0x54,
      0x15,
      0x00,
      0x25,
      0x7F,
      0x75,
      0x08,
      0x95,
      0x01,
      0x81,
      0x02,  // Contact Count
      0x85,
      0x02,
      0x09,
      0x55,
      0x25,
      max_contacts,
      0xB1,
      0x02,  // Contact Count Maximum (feature)
      0xC0,
    };
    d.insert(d.end(), std::begin(tail), std::end(tail));
    return [NSData dataWithBytes:d.data() length:d.size()];
  }

  /**
   * @brief Authenticate the Sunshine process holding the other end of the inherited socket.
   * @return Whether the peer is the direct parent, runs as this user, and has the expected signing identity.
   */
  bool authorized_parent() {
    int socket_type {};
    socklen_t size = sizeof(socket_type);
    if (getsockopt(tp::helper_fd, SOL_SOCKET, SO_TYPE, &socket_type, &size) < 0 || socket_type != SOCK_STREAM) {
      return false;
    }
    uid_t uid {};
    gid_t gid {};
    if (getpeereid(tp::helper_fd, &uid, &gid) != 0 || uid != geteuid()) {
      return false;
    }

    const auto parent = getppid();
    pid_t peer {};
    size = sizeof(peer);
    if (parent <= 1 || getsockopt(tp::helper_fd, SOL_LOCAL, LOCAL_PEERPID, &peer, &size) != 0 || peer != parent) {
      return false;
    }
    audit_token_t token {};
    size = sizeof(token);
    if (getsockopt(tp::helper_fd, SOL_LOCAL, LOCAL_PEERTOKEN, &token, &size) != 0) {
      return false;
    }

    const auto requirement = tp::same_team_requirement(CFSTR(SUNSHINE_TOUCH_HOST_ID));
    if (!requirement) {
      return false;
    }
    const tp::cf_ptr<CFDataRef> audit {CFDataCreate(nullptr, reinterpret_cast<const UInt8 *>(&token), sizeof(token)), CFRelease};
    const void *keys[] = {kSecGuestAttributeAudit};
    const void *values[] = {audit.get()};
    const tp::cf_ptr<CFDictionaryRef> attrs {
      CFDictionaryCreate(nullptr, keys, values, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks),
      CFRelease,
    };
    SecCodeRef code = nullptr;
    if (SecCodeCopyGuestWithAttributes(nullptr, attrs.get(), kSecCSDefaultFlags, &code) != errSecSuccess) {
      return false;
    }
    const tp::cf_ptr<SecCodeRef> guest {code, CFRelease};
    return SecCodeCheckValidity(guest.get(), kSecCSDefaultFlags, requirement.get()) == errSecSuccess;
  }

  /**
   * @brief Make and serve a virtual touchscreen on the requested active display.
   * @param display CoreGraphics display ID sent by Sunshine.
   */
  void serve(CGDirectDisplayID display) {
    const tp::cf_ptr<CFUUIDRef> uuid {CGDisplayIsActive(display) ? CGDisplayCreateUUIDFromDisplayID(display) : nullptr, CFRelease};
    if (!uuid) {
      tp::send_message(tp::helper_fd, tp::reply_t::invalid_display);
      return;
    }

    NSString *identifier = CFBridgingRelease(CFUUIDCreateString(nullptr, uuid.get()));
    const auto size = CGDisplayScreenSize(display);
    const auto width = size.width > 0 ? std::clamp(size.width, 10.0, 3000.0) : 300.0;
    const auto height = size.height > 0 ? std::clamp(size.height, 10.0, 3000.0) : 200.0;
    NSDictionary *properties = @{
      @kIOHIDReportDescriptorKey: make_descriptor(static_cast<int>(width), static_cast<int>(height)),
      @kIOHIDProductKey: @"Sunshine Touchscreen",
      @kIOHIDManufacturerKey: @"Sunshine",
      @kIOHIDTransportKey: @"Virtual",
      @kIOHIDSerialNumberKey: identifier,
      @kIOHIDPrimaryUsagePageKey: @0x0D,
      @kIOHIDPrimaryUsageKey: @0x04,
      @"displayUUID": identifier,
      @"Built-In": @NO,
    };
    const tp::cf_ptr<IOHIDUserDeviceRef> device {
      IOHIDUserDeviceCreateWithProperties(kCFAllocatorDefault, (__bridge CFDictionaryRef) properties, 0),
      CFRelease,
    };
    if (!device) {
      tp::send_message(tp::helper_fd, tp::reply_t::device_failed);
      return;
    }

    IOHIDUserDeviceRegisterGetReportBlock(device.get(), ^IOReturn(IOHIDReportType type, uint32_t id, uint8_t *report, CFIndex *length) {
      if (type != kIOHIDReportTypeFeature || id != 2 || *length < 2) {
        return kIOReturnUnsupported;
      }
      report[0] = 2;
      report[1] = max_contacts;
      *length = 2;
      return kIOReturnSuccess;
    });

    const auto cancelled = dispatch_semaphore_create(0);
    IOHIDUserDeviceSetCancelHandler(device.get(), ^{
      dispatch_semaphore_signal(cancelled);
    });
    const auto queue = dispatch_queue_create("sunshine.touch", DISPATCH_QUEUE_SERIAL);
    IOHIDUserDeviceSetDispatchQueue(device.get(), queue);
    IOHIDUserDeviceActivate(device.get());

    const auto submit = [&device](const tp::report_t &report) {
      return IOHIDUserDeviceHandleReportWithTimeStamp(
               device.get(),
               mach_absolute_time(),
               reinterpret_cast<const std::uint8_t *>(&report),
               sizeof(report)
             ) == kIOReturnSuccess;
    };

    // WindowServer attaches newly activated digitizers asynchronously. Give it time before the first touch.
    std::this_thread::sleep_for(300ms);
    tp::report_t last_report;
    const auto result = submit(last_report) ? tp::reply_t::ok : tp::reply_t::device_failed;
    if (tp::send_message(tp::helper_fd, result) && result == tp::reply_t::ok) {
      tp::report_t report;
      while (tp::receive(tp::helper_fd, report)) {
        if (!tp::valid_report(report) || !submit(report)) {
          tp::send_message(tp::helper_fd, tp::reply_t::report_failed);
          break;
        }
        last_report = report;
        if (!tp::send_message(tp::helper_fd, tp::reply_t::ok)) {
          break;
        }
      }
    }

    // EOF also covers a Sunshine crash. Explicitly lift any fingers before removing the device.
    tp::report_t released;
    for (int i = 0; i < last_report.count; ++i) {
      auto contact = last_report.contacts[i];
      if (contact.flags == tp::finger_down) {
        contact.flags = tp::confidence;
        released.contacts[released.count++] = contact;
      }
    }
    if (released.count != 0) {
      submit(released);
      submit({});
    }

    IOHIDUserDeviceCancel(device.get());
    if (dispatch_semaphore_wait(cancelled, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC)) != 0) {
      // An activated IOHIDUserDevice cannot be released before its cancellation handler completes.
      _exit(1);
    }
  }
}  // namespace

/** @brief Serve one authenticated Sunshine connection and exit when its socket closes. */
int main(int argc, char **) {
  @autoreleasepool {
    const int enabled = 1;
    if (argc != 1 || !authorized_parent() || setsockopt(tp::helper_fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)) != 0) {
      return 1;
    }
    CGDirectDisplayID display {};
    if (!tp::receive(tp::helper_fd, display)) {
      return 1;
    }
    serve(display);
    return 0;
  }
}
