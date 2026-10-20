#pragma once
#include "Domain.hpp"

namespace rps {
class IRoundResolver {
 public:
  virtual ~IRoundResolver() = default;
  [[nodiscard]] virtual Outcome resolve(Move first, Move second) const noexcept = 0;
};

class ClassicRPSRoundResolver final : public IRoundResolver {
 public:
  [[nodiscard]] Outcome resolve(Move first, Move second) const noexcept override;
};

}  // namespace rps
