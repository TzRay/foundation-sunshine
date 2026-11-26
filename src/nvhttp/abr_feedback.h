#pragma once

#include "src/streaming/abr.h"
#include <nlohmann/json.hpp>
#include <limits>

namespace nvhttp::abr_api {
  inline std::optional<abr::network_feedback_t> parse_feedback(const nlohmann::json &body) {
    abr::network_feedback_t feedback {
      body.value("packetLoss", 0.0), body.value("rttMs", 0.0), body.value("decodeFps", 0.0),
      body.value("droppedFrames", 0), body.value("currentBitrate", 0), std::nullopt
    };
    if (!body.contains("packetSample")) return feedback;
    const auto &sample = body.at("packetSample");
    for (const char *field : {"expected", "missing", "coverageGaps", "deliveredFrames"}) {
      if (!sample.contains(field) || !sample[field].is_number_integer() ||
          sample[field] < 0 || sample[field] > std::numeric_limits<std::uint32_t>::max()) return {};
    }
    if (!sample.contains("trusted") || !sample["trusted"].is_boolean() ||
        sample["missing"] > sample["expected"]) return {};
    feedback.packets = abr::packet_sample_t {
      sample["expected"], sample["missing"], sample["coverageGaps"], sample["deliveredFrames"],
      sample["trusted"], sample.value("resetWindow", false)
    };
    return feedback;
  }
}  // namespace nvhttp::abr_api
