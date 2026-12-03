/**
 * @file src/platform/macos/touch_ipc.h
 * @brief Transport and signing checks for Sunshine's macOS touch helper.
 */
#pragma once

#include <cerrno>
#include <memory>
#include <Security/Security.h>
#include <sys/socket.h>
#include <type_traits>

namespace platf::macos::touch {
  /** @brief Owns a Core Foundation object with a retained reference. */
  template<class T>
  using cf_ptr = std::unique_ptr<std::remove_pointer_t<T>, decltype(&CFRelease)>;

  /**
   * @brief Read an entire fixed-size message from the socket.
   * @param fd Connected socket.
   * @param message Message to fill.
   * @return Whether a complete message was received.
   */
  template<class T>
  bool receive(int fd, T &message) {
    ssize_t count;
    do {
      count = ::recv(fd, &message, sizeof(message), MSG_WAITALL);
    } while (count < 0 && errno == EINTR);
    return count == static_cast<ssize_t>(sizeof(message));
  }

  /**
   * @brief Send an entire fixed-size message over the socket.
   * @param fd Connected socket with SO_NOSIGPIPE enabled.
   * @param message Message to send.
   * @return Whether the complete message was sent.
   */
  template<class T>
  bool send_message(int fd, const T &message) {
    ssize_t count;
    do {
      count = ::send(fd, &message, sizeof(message), 0);
    } while (count < 0 && errno == EINTR);
    return count == static_cast<ssize_t>(sizeof(message));
  }

  /**
   * @brief Create a signing requirement matching Apple's trust anchor and this executable's signing team.
   * @param identifier Required signing identifier, or nullptr to allow any identifier on the same team.
   * @return The requirement, or an empty handle for an ad-hoc or unsigned executable.
   */
  inline cf_ptr<SecRequirementRef> same_team_requirement(CFStringRef identifier = nullptr) {
    SecCodeRef self = nullptr;
    SecStaticCodeRef code = nullptr;
    CFDictionaryRef info = nullptr;
    cf_ptr<SecRequirementRef> result {nullptr, CFRelease};
    if (SecCodeCopySelf(kSecCSDefaultFlags, &self) != errSecSuccess) {
      return result;
    }
    const cf_ptr<SecCodeRef> self_guard {self, CFRelease};
    if (SecCodeCopyStaticCode(self, kSecCSDefaultFlags, &code) != errSecSuccess) {
      return result;
    }
    const cf_ptr<SecStaticCodeRef> code_guard {code, CFRelease};
    if (SecCodeCopySigningInformation(code, kSecCSSigningInformation, &info) != errSecSuccess) {
      return result;
    }
    const cf_ptr<CFDictionaryRef> info_guard {info, CFRelease};
    const auto team = static_cast<CFStringRef>(CFDictionaryGetValue(info, kSecCodeInfoTeamIdentifier));
    if (!team) {
      return result;
    }

    const cf_ptr<CFStringRef> expression {
      identifier ?
        CFStringCreateWithFormat(nullptr, nullptr, CFSTR("anchor apple generic and certificate leaf[subject.OU] = \"%@\" and identifier \"%@\""), team, identifier) :
        CFStringCreateWithFormat(nullptr, nullptr, CFSTR("anchor apple generic and certificate leaf[subject.OU] = \"%@\""), team),
      CFRelease,
    };
    SecRequirementRef requirement = nullptr;
    if (SecRequirementCreateWithString(expression.get(), kSecCSDefaultFlags, &requirement) == errSecSuccess) {
      result.reset(requirement);
    }
    return result;
  }
}  // namespace platf::macos::touch
