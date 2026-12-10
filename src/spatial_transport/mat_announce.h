#pragma once
#include "mat_live_session.h"
#include <unordered_map>
extern "C" {
#include "../../third-party/moonlight-common-c/src/Rtsp.h"
}

namespace rtsp_stream {
  using announce_args_t = std::unordered_map<std::string_view, std::string_view>;

  inline const char *parse_announce_arguments(std::string_view payload, announce_args_t &args) {
    while (!payload.empty()) {
      auto end = payload.find_first_of("\r\n");
      auto line = payload.substr(0, end);
      payload.remove_prefix(end == payload.npos ? payload.size() : end + 1);
      if (!line.starts_with("a=")) continue;
      auto colon = line.find(':');
      if (colon == line.npos || colon < 3) return "Bad Request";
      auto name = line.substr(2, colon - 2);
      auto value = line.substr(colon + 1);
      if (value.ends_with(' ')) value.remove_suffix(1);
      if (!args.emplace(name, value).second) {
        if (name == "x-ml-video.usbStreamVersion") return "Duplicate USB video version";
        if (name == "x-ml-general.endpointAutoRefreshVersion") return "Duplicate endpoint refresh version";
        if (name == "x-ml-audio.codec" || name.starts_with("x-ml-audio.mat-")) return "Bad Request";
      }
    }
    return nullptr;
  }

  // Validate the live/diagnostic boundary and select only negotiated extensions.
  inline const char *select_mat_audio(const announce_args_t &args, spatial_transport::LiveSession *live,
                                     bool audio_ready, bool require_live) {
    auto codec = args.at("x-ml-audio.codec");
    for (const auto &[name, value] : args) {
      if (!name.starts_with("x-ml-audio.mat-")) continue;
      if (codec != MAT_LIVE_NAME) return "MAT attributes require explicit live MAT codec";
      if (!name.starts_with("x-ml-audio.mat-live") && name != "x-ml-audio.mat-background-pause")
        return "Mixed live/diagnostic MAT attributes";
    }
    if (codec != MAT_LIVE_NAME) return require_live ? "Requested MAT cannot fall back to another codec" : nullptr;
    const auto value = [&args](std::string_view key) {
      auto it = args.find(key);
      return it == args.end() ? std::string {} : std::string(it->second);
    };
    if (!audio_ready || !spatial_transport::accept_live(live, value("x-ml-audio.mat-live"),
          value("x-ml-audio.mat-live-carrier"), value("x-ml-audio.mat-live-clock"),
          value("x-ml-audio.mat-live-crypto"), value("x-ml-audio.mat-live-epoch"),
          value("x-ml-audio.mat-live-domain"))) return "Native live MAT source/profile unavailable";
    const auto recovery = value("x-ml-audio.mat-live-recovery");
    if (!recovery.empty() && ((recovery != "1" && recovery != "2") || !live->recovery_supported))
      return "MAT audio recovery unavailable";
    live->recovery_selected = recovery == "2" ? 2 : recovery == "1" ? 1 : 0;
    live->background_selected = live->recovery_selected == 2 && value("x-ml-audio.mat-background-pause") == "1";
    return nullptr;
  }

  struct mat_live_response_headers_t {
    std::string live_epoch, live_domain, live_ssrc;
    OPTION_ITEM codec {}, carrier {}, clock {}, crypto {}, epoch {}, domain {}, recovery {}, ssrc {}, background {};
    explicit mat_live_response_headers_t(const spatial_transport::LiveSession *live) {
      if (live) {
        live_epoch = std::to_string(live->profile.epoch);
        live_domain = std::to_string(live->profile.domain);
        codec.option = const_cast<char *>("X-SS-Audio-Codec");
        codec.content = const_cast<char *>(MAT_LIVE_NAME);
        carrier.option = const_cast<char *>("X-SS-Mat-Carrier");
        carrier.content = const_cast<char *>(MAT_CARRIER);
        clock.option = const_cast<char *>("X-SS-Mat-Clock");
        clock.content = const_cast<char *>(MAT_CLOCK);
        crypto.option = const_cast<char *>("X-SS-Mat-Live-Crypto");
        crypto.content = const_cast<char *>(MAT_LIVE_CRYPTO);
        epoch.option = const_cast<char *>("X-SS-Mat-Live-Epoch");
        epoch.content = live_epoch.data();
        domain.option = const_cast<char *>("X-SS-Mat-Live-Domain");
        domain.content = live_domain.data();
        codec.next = &carrier;
        carrier.next = &clock;
        clock.next = &crypto;
        crypto.next = &epoch;
        epoch.next = &domain;
        if (live->recovery_selected) {
          recovery.option = const_cast<char *>("X-SS-Mat-Live-Recovery");
          recovery.content = const_cast<char *>(live->recovery_selected == 2 ? "2" : "1");
          domain.next = &recovery;
          if (live->recovery_selected == 2) {
            live_ssrc = std::to_string(live->ssrc);
            ssrc.option = const_cast<char *>("X-SS-Mat-Live-Ssrc");
            ssrc.content = live_ssrc.data();
            recovery.next = &ssrc;
            if (live->background_selected) {
              background.option = const_cast<char *>("X-SS-Mat-Background-Pause");
              background.content = const_cast<char *>("1");
              ssrc.next = &background;
            }
          }
        }
      }
    }
    void
    attach(OPTION_ITEM &head) {
      if (!codec.option) return;
      auto tail = &head;
      while (tail->next) tail = tail->next;
      tail->next = &codec;
    }
  };
}
