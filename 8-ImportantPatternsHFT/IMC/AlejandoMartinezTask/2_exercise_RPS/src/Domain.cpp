#include "Domain.hpp"

#include <stdexcept>
#include <utility>

namespace rps {

std::string_view to_string(const Move move) noexcept {
  switch (move) {
    case Move::Rock:
      return "rock";
    case Move::Paper:
      return "paper";
    case Move::Scissors:
      return "scissors";
  }

  std::unreachable();
}

std::string_view to_string(const Outcome outcome) noexcept {
  switch (outcome) {
    case Outcome::PlayerOneWins:
      return "Player One wins";
    case Outcome::PlayerTwoWins:
      return "Player Two wins";
    case Outcome::Draw:
      return "Draw";
  }

  std::unreachable();
}

}  // namespace rps