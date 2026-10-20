#include "Game.hpp"

#include <stdexcept>

#include "Player.hpp"
#include "RoundResolver.hpp"

namespace rps {
Game::Game(IPlayer& first_player, IPlayer& second_player, const IRoundResolver& resolver,
           std::size_t n_rounds)
    : first_player_{first_player},
      second_player_{second_player},
      resolver_{resolver},
      n_rounds_{n_rounds} {
  if (n_rounds_ == 0) {
    throw std::invalid_argument("Number of Rounds must be bigger than 0");
  }
}

MatchResult Game::play() {
  MatchResult match;
  std::vector<RoundResult> results;
  results.reserve(n_rounds_);

  for (std::size_t n = 0; n < n_rounds_; ++n) {
    const Move first_move = first_player_.choose_move();
    const Move second_move = second_player_.choose_move();

    const RoundResult round_result{.move_player_one = first_move,
                                   .move_player_two = second_move,
                                   .outcome = resolver_.resolve(first_move, second_move)};

    first_player_.observe(round_result);
    second_player_.observe(round_result);

    results.push_back(round_result);
  }

  match.winner = determine_winner(results);
  match.round_results = std::move(results);

  return match;
}

// A match consists of a fixed positive number of rounds.
// The player who wins more rounds wins the match.
// Drawn rounds contribute no point.
// Equal round-win counts result in a drawn match.
MatchWinner Game::determine_winner(const std::vector<RoundResult>& results) const noexcept {
  std::size_t first_player_wins = 0;
  std::size_t second_player_wins = 0;

  for (const RoundResult& result : results) {
    switch (result.outcome) {
      case (Outcome::PlayerOneWins):
        ++first_player_wins;
        break;
      case (Outcome::PlayerTwoWins):
        ++second_player_wins;
        break;
      case (Outcome::Draw):
        break;
    }
  }
  if (first_player_wins > second_player_wins) {
    return MatchWinner::PlayerOneWins;
  }

  if (second_player_wins > first_player_wins) {
    return MatchWinner::PlayerTwoWins;
  }

  return MatchWinner::Draw;
}

}  // namespace rps