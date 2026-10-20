#pragma once

#include <cstddef>
#include <vector>

#include "Domain.hpp"

namespace rps {
class IPlayer;
class IRoundResolver;

class Game {
 public:
  Game(IPlayer& first_player, IPlayer& second_player, const IRoundResolver& resolver,
       std::size_t n_rounds);

  [[nodiscard]] MatchResult play();

 private:
  [[nodiscard]] MatchWinner determine_winner(
      const std::vector<RoundResult>& results) const noexcept;

  IPlayer& first_player_;
  IPlayer& second_player_;
  const IRoundResolver& resolver_;
  std::size_t n_rounds_;
};

}  // namespace rps