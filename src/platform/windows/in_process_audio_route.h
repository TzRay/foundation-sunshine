#pragma once
#include "audio_route_state.h"
#include <map>
#include <mutex>
#include <optional>

namespace audio_route {
  // The process backend uses the same per-role transaction as the user helper.
  // Windows privileges and COM interfaces stay on the audio controller.
  struct InProcessAudioRoute {
    BedRouteState roles;
    std::string assigned;

    bool outstanding() const {
      return roles.owner.pid || roles.pending.pid;
    }

    // A failed rollback may still own a role before the first acquisition was
    // committed. Use its pre-switch value when a new context selects host audio.
    std::wstring original_endpoint(size_t role, const std::wstring &current) const {
      const auto &prior = roles.pending.pid && current == roles.target && !roles.before[role].empty() ?
        roles.before[role] : current;
      return roles.owns(role, prior) ? roles.original[role] : prior;
    }

    template<class Owner, class Format, class Read, class Write, class Failed>
    bool apply(const std::string &host, const std::string &target, bool keep,
               Owner owner, Format format, Read read, Write write, Failed failed) {
      // Default WASAPI capture follows eConsole (role 0). A busy headset
      // role still needs cleanup but does not prevent capture from the console.
      bool console_ready = true;
      auto role_failed = [&](size_t role, const char *message) {
        if (role == 0) console_ready = false;
        failed(role, message);
      };
      if (target.empty() || (target == host && !keep)) {
        release(read, write, role_failed);
        return console_ready;
      }
      if (assigned == target && !roles.pending.pid) {
        if (keep) roles.enforce(roles.owner, read, write, role_failed);
        return console_ready;
      }
      auto endpoint = format(target);
      if (!endpoint) return false;
      roles.take(owner(), *endpoint, read, write, [](const auto &) {}, failed);
      assigned = target;
      return true;
    }

    template<class Read, class Write, class Failed>
    bool release(Read read, Write write, Failed failed) {
      assigned.clear(); // Never reassert the streaming target during restoration.
      return roles.release(roles.owner, read, write, [](const auto &) {}, failed);
    }
  };

  // Only unsuccessful cleanup is transferred between successive audio contexts.
  // An identity is the interactive SID in the host's session, or the fixed process
  // identity while the session has no user. No device or token handles are retained.
  class DeferredAudioRoutes {
    std::mutex mutex_;
    std::map<std::wstring, InProcessAudioRoute> pending_;

  public:
    bool empty() {
      std::lock_guard lock(mutex_);
      return pending_.empty();
    }
    InProcessAudioRoute take(const std::wstring &user) {
      std::lock_guard lock(mutex_);
      auto node = pending_.extract(user);
      return node ? std::move(node.mapped()) : InProcessAudioRoute {};
    }
    // A probe runs before capture, including after waiting for the first
    // device. Park the previous user's unfinished cleanup without applying it.
    template<class User>
    void select_for_probe(User get_user, std::optional<std::wstring> &selected, InProcessAudioRoute &route) {
      if (!selected && empty()) return;
      const auto user = get_user();
      if (selected == user) return;
      if (route.outstanding()) {
        if (!route.assigned.empty()) throw std::runtime_error("The active audio route belongs to another signed-in user");
        defer(*selected, std::move(route));
      }
      route = take(user);
      selected = user;
    }
    void defer(const std::wstring &user, InProcessAudioRoute &&route) {
      std::lock_guard lock(mutex_);
      route.assigned.clear();
      pending_.emplace(user, std::move(route));
    }
  };
}

