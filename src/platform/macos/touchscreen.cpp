/**
 * @file src/platform/macos/touchscreen.cpp
 * @brief Starting the macOS touch helper and routing each client's touch events.
 */

// platform includes
#include <ApplicationServices/ApplicationServices.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

// standard includes
#include <array>
#include <chrono>
#include <filesystem>
#include <thread>

// local includes
#include "display_helpers.h"
#include "src/logging.h"
#include "src/platform/virtualhid_input.h"
#include "touch_ipc.h"
#include "touchscreen.h"

using namespace std::literals;

namespace platf::macos::touch {
  namespace {
    /**
     * @brief Resolve the only permitted helper location relative to the Sunshine executable.
     * @return Helper bundle path, or an empty path when Sunshine is outside an app bundle.
     */
    std::filesystem::path helper_bundle() {
      std::uint32_t length = 0;
      if (_NSGetExecutablePath(nullptr, &length) == 0 || length == 0) {
        return {};
      }
      std::string path(length, '\0');
      if (_NSGetExecutablePath(path.data(), &length) != 0) {
        return {};
      }

      std::error_code ec;
      const auto executable = std::filesystem::canonical(path.c_str(), ec);
      if (ec || executable.parent_path().filename() != "MacOS") {
        return {};
      }
      return executable.parent_path().parent_path() / "Helpers/SunshineTouch.app";
    }

    /**
     * @brief Verify the bundled helper before spawning it.
     * @param bundle Resolved path of the nested helper app.
     * @return Whether the helper is validly signed by the same Apple team as Sunshine.
     */
    bool authorized_helper(const std::filesystem::path &bundle) {
      const auto requirement = same_team_requirement();
      if (bundle.empty() || !requirement) {
        return false;
      }
      const auto &path = bundle.native();
      const cf_ptr<CFURLRef> url {
        CFURLCreateFromFileSystemRepresentation(nullptr, reinterpret_cast<const UInt8 *>(path.data()), path.size(), true),
        CFRelease,
      };
      SecStaticCodeRef code = nullptr;
      if (!url || SecStaticCodeCreateWithPath(url.get(), kSecCSDefaultFlags, &code) != errSecSuccess) {
        return false;
      }
      const cf_ptr<SecStaticCodeRef> guard {code, CFRelease};
      return SecStaticCodeCheckValidity(guard.get(), kSecCSDefaultFlags, requirement.get()) == errSecSuccess;
    }

    /**
     * @brief Spawn the helper with only its private IPC socket and the standard descriptors.
     * @param path Helper executable path.
     * @param fd Child socket.
     * @return The PID, or zero on failure.
     */
    pid_t spawn_helper(std::string path, int fd) {
      posix_spawn_file_actions_t actions {};
      if (posix_spawn_file_actions_init(&actions) != 0) {
        return 0;
      }
      posix_spawnattr_t attrs {};
      if (posix_spawnattr_init(&attrs) != 0) {
        posix_spawn_file_actions_destroy(&actions);
        return 0;
      }

      pid_t pid = 0;
      std::array<char *, 2> argv {path.data(), nullptr};
      char *env[] = {nullptr};
      if (posix_spawnattr_setflags(&attrs, POSIX_SPAWN_CLOEXEC_DEFAULT) == 0 && posix_spawn_file_actions_adddup2(&actions, fd, helper_fd) == 0) {
        if (posix_spawn(&pid, path.c_str(), &actions, &attrs, argv.data(), env) != 0) {
          pid = 0;
        }
      }
      posix_spawnattr_destroy(&attrs);
      posix_spawn_file_actions_destroy(&actions);
      return pid;
    }
  }  // namespace

  /** @brief Owns a helper process, its private socket, and the corresponding HID device. */
  class helper_t {
  public:
    /**
     * @brief Take ownership of the running process and its socket.
     * @param pid Spawned helper PID.
     * @param fd Connected socket.
     */
    helper_t(pid_t pid, int fd):
        pid {pid},
        fd {fd} {}

    /** @brief Close IPC so the helper releases its contacts, then reap the process. */
    ~helper_t() {
      close(fd);
      const auto deadline = std::chrono::steady_clock::now() + 1200ms;
      do {
        const auto result = waitpid(pid, nullptr, WNOHANG);
        if (result == pid || (result < 0 && errno != EINTR)) {
          return;
        }
        std::this_thread::sleep_for(5ms);
      } while (std::chrono::steady_clock::now() < deadline);

      kill(pid, SIGKILL);
      while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
      }
    }

    helper_t(const helper_t &) = delete;
    helper_t &operator=(const helper_t &) = delete;

    /**
     * @brief Start the helper and check whether it can submit reports.
     * @param display Active display to associate with the digitizer.
     * @return Initialized helper, or an empty handle.
     */
    static std::unique_ptr<helper_t> start(CGDirectDisplayID display) {
      const auto bundle = helper_bundle();
      if (!authorized_helper(bundle)) {
        BOOST_LOG(debug) << "macOS touch requires a signed Sunshine Touch helper from the same Apple team"sv;
        return {};
      }

      int sockets[2];
      if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0) {
        BOOST_LOG(warning) << "Unable to open the macOS touch helper socket"sv;
        return {};
      }

      const timeval timeout {2, 0};
      const int enabled = 1;
      const auto configured =
        fcntl(sockets[0], F_SETFD, FD_CLOEXEC) == 0 &&
        fcntl(sockets[1], F_SETFD, FD_CLOEXEC) == 0 &&
        setsockopt(sockets[0], SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)) == 0 &&
        setsockopt(sockets[0], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0 &&
        setsockopt(sockets[0], SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0;
      const auto pid = configured ? spawn_helper((bundle / "Contents/MacOS/sunshine-touch-helper").string(), sockets[1]) : 0;
      close(sockets[1]);
      if (pid <= 0) {
        close(sockets[0]);
        BOOST_LOG(warning) << "Unable to start the macOS touch helper"sv;
        return {};
      }

      auto helper = std::make_unique<helper_t>(pid, sockets[0]);
      reply_t reply {};
      if (!send_message(sockets[0], display) || !receive(sockets[0], reply)) {
        BOOST_LOG(warning) << "macOS touch helper did not accept the connection"sv;
        return {};
      }
      if (reply != reply_t::ok) {
        BOOST_LOG(warning) << (reply == reply_t::invalid_display ? "macOS touch display is inactive"sv : "Unable to create the macOS virtual touchscreen. Check the helper's Virtual HID entitlement and provisioning profile."sv);
        return {};
      }
      return helper;
    }

    /**
     * @brief Submit a frame and wait for its IOKit status.
     * @param report Complete HID report.
     * @return Whether IOKit accepted the report.
     */
    bool submit(const report_t &report) const {
      reply_t reply {};
      return send_message(fd, report) && receive(fd, reply) && reply == reply_t::ok;
    }

  private:
    pid_t pid;  ///< Spawned child process.
    int fd;  ///< Parent socket.
  };
}  // namespace platf::macos::touch

namespace platf::macos {
  bool touchscreen_available(std::uint32_t display) {
    return static_cast<bool>(touch::helper_t::start(display));
  }

  touchscreen_t::touchscreen_t() = default;
  touchscreen_t::~touchscreen_t() = default;

  void touchscreen_t::reset(virtualhid::input_context_t &mouse) {
    helper.reset();
    contacts = {};
    display.reset();
    if (mouse_pointer) {
      virtualhid::button_mouse(mouse, 1, true);
      mouse_pointer.reset();
    }
  }

  void touchscreen_t::update(virtualhid::input_context_t &mouse, const touch_port_t &port, const touch_input_t &event) {
    const bool down = event.eventType == LI_TOUCH_EVENT_DOWN;
    const bool move = event.eventType == LI_TOUCH_EVENT_MOVE;
    const bool release = event.eventType == LI_TOUCH_EVENT_UP || event.eventType == LI_TOUCH_EVENT_CANCEL;
    const bool cancel_all = event.eventType == LI_TOUCH_EVENT_CANCEL_ALL;

    if (!down && !move && !release && !cancel_all) {
      return;
    }

    const auto selected = display_helpers::parse_display_id(port.output_name);
    if (!cancel_all && !selected) {
      return;
    }
    if (!cancel_all && selected != display) {
      reset(mouse);
      if (!down) {
        return;
      }
      display = selected;
      helper = touch::helper_t::start(*selected);
      if (helper) {
        BOOST_LOG(info) << "macOS virtual touchscreen active on display "sv << *selected;
      }
    }

    if (helper) {
      const auto frame = down || move ?
                           contacts.update(event.pointerId, down, event.x, event.y, event.contactAreaMajor / port.width, event.contactAreaMinor / port.height) :
                           contacts.release(cancel_all ? std::nullopt : std::optional {event.pointerId});
      if (!frame) {
        return;
      }
      // Active fingers follow any lift records, so the last record tells us whether to clear the digitizer.
      const bool all_lifted = frame->contacts[frame->count - 1].flags == touch::confidence;
      if (helper->submit(*frame) && (!all_lifted || helper->submit({}))) {
        return;
      }

      BOOST_LOG(warning) << "macOS touch helper stopped accepting reports, using mouse fallback"sv;
      helper.reset();
      contacts = {};
      // A failed move may be the only opportunity to start the fallback drag for this finger.
      update_mouse(mouse, port, event, down || move);
      return;
    }

    update_mouse(mouse, port, event, down);
  }

  void touchscreen_t::update_mouse(virtualhid::input_context_t &mouse, const touch_port_t &port, const touch_input_t &event, bool start) {
    if (event.eventType == LI_TOUCH_EVENT_CANCEL_ALL || event.eventType == LI_TOUCH_EVENT_CANCEL || event.eventType == LI_TOUCH_EVENT_UP) {
      if (mouse_pointer && (event.eventType == LI_TOUCH_EVENT_CANCEL_ALL || *mouse_pointer == event.pointerId)) {
        virtualhid::button_mouse(mouse, 1, true);
        mouse_pointer.reset();
      }
      return;
    }
    if (!mouse_pointer && !start) {
      return;
    }
    if (mouse_pointer && *mouse_pointer != event.pointerId) {
      return;
    }

    // The normalized touch port carries the display dimensions. The shared mouse also needs the desktop bounds.
    auto viewport = port;
    const auto desktop = display_helpers::active_desktop_bounds(*display);
    viewport.width = static_cast<int>(desktop.size.width);
    viewport.height = static_cast<int>(desktop.size.height);
    const auto x = static_cast<float>(port.offset_x) + std::clamp(event.x, 0.0F, 1.0F) * port.logical_width;
    const auto y = static_cast<float>(port.offset_y) + std::clamp(event.y, 0.0F, 1.0F) * port.logical_height;
    virtualhid::abs_mouse(mouse, viewport, x, y);
    if (!mouse_pointer) {
      virtualhid::button_mouse(mouse, 1, false);
      mouse_pointer = event.pointerId;
    }
  }
}  // namespace platf::macos
