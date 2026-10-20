#pragma once

#include <optional>
#include <utility>

#include "Domain.hpp"

namespace rps {

class IStrategy {
 public:
  virtual ~IStrategy() = default;

  [[nodiscard]] virtual Move choose_move(
      const std::optional<PlayerRoundView>& previous_round_) const = 0;
};

class CounterStrategy final : public IStrategy {
 public:
  [[nodiscard]] virtual Move choose_move(
      const std::optional<PlayerRoundView>& previous_round) const override {
    if (!previous_round) {
      return Move::Rock;
    }
    return move_that_beats(previous_round->opponent_move);
  }

 private:
  [[nodiscard]] static constexpr Move move_that_beats(Move move) noexcept {
    switch (move) {
      case Move::Rock: {
        return Move::Paper;
      }
      case Move::Paper: {
        return Move::Scissors;
      }
      case Move::Scissors: {
        return Move::Rock;
      }
    }
    // All valid Move enumerators are handled above.
    std::unreachable();
  }
};

class AlwaysPaperStrategy final : public IStrategy {
 public:
  [[nodiscard]] Move choose_move(const std::optional<PlayerRoundView>&) const override {
    return Move::Paper;
  }
};

}  // namespace rps
