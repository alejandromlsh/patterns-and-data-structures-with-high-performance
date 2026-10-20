#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace rps {

enum class Move { Rock, Paper, Scissors };

enum class Outcome { PlayerOneWins, PlayerTwoWins, Draw };

enum class PlayerSide { One, Two };

using MatchWinner = Outcome;

struct RoundResult {
  Move move_player_one;
  Move move_player_two;
  Outcome outcome;
};

struct PlayerRoundView {
  Move own_move;
  Move opponent_move;
  Outcome outcome;
};

struct MatchResult {
  std::vector<RoundResult> round_results;
  MatchWinner winner;
};

[[nodiscard]] std::string_view to_string(Move move) noexcept;
[[nodiscard]] std::string_view to_string(Outcome outcome) noexcept;
[[nodiscard]] std::string_view to_string(MatchWinner winner) noexcept;

}  // namespace rps
