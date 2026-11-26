#pragma once
#include <chrono>
#include <functional>

namespace spatial_audio {
  class NativeMatPipeSource;

  // A stream owns its source and selected endpoint across transport recoveries.
  class MatSessionSource {
  public:
    using Deadline = std::chrono::steady_clock::time_point;
    using Cancelled = std::function<bool()>;
    enum class Pipe { acquire, reuse };
    virtual ~MatSessionSource() = default;
    virtual void ensure_ready(Pipe pipe, Deadline deadline, const Cancelled &cancelled) = 0;
    virtual void verify(const NativeMatPipeSource &pipe) const = 0;
  };
}
