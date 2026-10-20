#include "Player.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>

#include "Strategy.hpp"

namespace rps {
HumanPlayer::HumanPlayer(std::string name) : name_{std::move(name)} {}

std::string_view HumanPlayer::name() const noexcept { return name_; }

std::optional<Move> HumanPlayer::parse_move(std::string& input) const {
  std::ranges::transform(input, input.begin(),
                         [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

  if (input == "rock" || input == "r") {
    return Move::Rock;
  }
  if (input == "paper" || input == "p") {
    return Move::Paper;
  }
  if (input == "scissors" || input == "scissor" || input == "s") {
    return Move::Scissors;
  }

  return std::nullopt;
}

Move HumanPlayer::choose_move() {
  while (true) {
    std::cout << name_ << ": choose rock, paper, or scissors: ";

    std::string input;
    if (!(std::cin >> input)) {
      throw std::runtime_error("Input stream closed");
    }

    if (const auto move = parse_move(input)) {
      return move.value();
    }

    std::cout << "Invalid move. Please enter rock, paper, or scissors.\n";
  }
}

BotPlayer::BotPlayer(std::string name, const IStrategy& strategy, PlayerSide side)
    : name_{std::move(name)}, strategy_{strategy}, side_{side} {}

std::string_view BotPlayer::name() const noexcept { return name_; }

Move BotPlayer::choose_move() { return strategy_.choose_move(previous_round_); }

void BotPlayer::observe(const RoundResult& round_result) {
  if (side_ == PlayerSide::One) {
    previous_round_ = PlayerRoundView{
        .own_move = round_result.move_player_one,
        .opponent_move = round_result.move_player_two,
        .outcome = round_result.outcome,
    };
    return;
  }

  previous_round_ = PlayerRoundView{
      .own_move = round_result.move_player_two,
      .opponent_move = round_result.move_player_one,
      .outcome = round_result.outcome,
  };
}

}  // namespace rps