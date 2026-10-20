#include "RoundResolver.hpp"

namespace rps {
Outcome ClassicRPSRoundResolver::resolve(Move first, Move second) const noexcept {
  if (first == second) {
    return Outcome::Draw;
  }

  if ((first == Move::Paper && second == Move::Rock) ||
      (first == Move::Scissors && second == Move::Paper) ||
      (first == Move::Rock && second == Move::Scissors)) {
    return Outcome::PlayerOneWins;
  }
  return Outcome::PlayerTwoWins;
}
}  // namespace rps
