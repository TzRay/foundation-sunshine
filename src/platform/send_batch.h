#pragma once

#include <cstddef>

namespace platf {
  enum class batch_send_status_e {
    accepted,
    fallback,  // The unsent suffix may be submitted as individual datagrams.
    would_block,
    failed,    // Acceptance is unknown; do not blindly replay this batch.
  };

  struct batch_send_result_t {
    // Socket acceptance, not NIC transmission or remote delivery.
    std::size_t packets_accepted;
    batch_send_status_e status;
    int error = 0;
  };
}  // namespace platf
