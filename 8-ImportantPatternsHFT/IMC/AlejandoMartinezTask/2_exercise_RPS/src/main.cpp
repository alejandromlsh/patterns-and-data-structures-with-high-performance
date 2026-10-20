#include <iostream>

#include "Game.hpp"
#include "Player.hpp"
#include "RoundResolver.hpp"
#include "Strategy.hpp"

namespace {

enum class GameMode { HumanVsHuman = 1, HumanVsBot, BotVsBot };

void print_match_winner(const rps::MatchResult& result, const rps::IPlayer& player_one,
                        const rps::IPlayer& player_two) {
  using namespace rps;

  switch (result.winner) {
    case MatchWinner::PlayerOneWins: {
      std::cout << player_one.name() << " wins the match.\n";
      return;
    }

    case MatchWinner::PlayerTwoWins: {
      std::cout << player_two.name() << " wins the match.\n";
      return;
    }

    case MatchWinner::Draw: {
      std::cout << "The match is a draw.\n";
      return;
    }
  }

  std::unreachable();
}

void print_round_results(const rps::MatchResult& result) {
  for (std::size_t i = 0; i < result.round_results.size(); ++i) {
    const auto& round = result.round_results[i];

    std::cout << "Round " << i + 1 << ": " << to_string(round.move_player_one) << " vs "
              << to_string(round.move_player_two) << " — " << to_string(round.outcome) << '\n';
  }
}

}  // namespace

using namespace rps;

int main() {
  std::cout << "Choose game mode:\n"
            << "1. Human vs Human\n"
            << "2. Human vs Bot\n"
            << "3. Bot vs Bot\n"
            << "Option: ";

  int mode_input{};
  if (!(std::cin >> mode_input) || mode_input < 1 || mode_input > 3) {
    std::cerr << "Invalid game mode.\n";
    return 1;
  }

  std::cout << "Number of rounds: ";

  std::size_t number_of_rounds{};
  if (!(std::cin >> number_of_rounds) || number_of_rounds == 0) {
    std::cerr << "Number of rounds must be greater than zero.\n";
    return 1;
  }

  const auto mode = static_cast<GameMode>(mode_input);
  ClassicRPSRoundResolver resolver;

  switch (mode) {
    case GameMode::HumanVsHuman: {
      HumanPlayer alice{"Alice"};
      HumanPlayer bob{"Bob"};

      Game game{alice, bob, resolver, number_of_rounds};
      const MatchResult result = game.play();

      print_round_results(result);
      print_match_winner(result, alice, bob);
      break;
    }

    case GameMode::HumanVsBot: {
      CounterStrategy strategy;
      HumanPlayer alice{"Alice"};
      BotPlayer bot{"Bot", strategy, PlayerSide::Two};

      Game game{alice, bot, resolver, number_of_rounds};
      const MatchResult result = game.play();

      print_round_results(result);
      print_match_winner(result, alice, bot);
      break;
    }

    case GameMode::BotVsBot: {
      CounterStrategy move_strategy;
      AlwaysPaperStrategy paper_strategy;

      BotPlayer strategy_bot{"StrategyBot", move_strategy, PlayerSide::One};
      BotPlayer always_paper_bot{"PaperBot", paper_strategy, PlayerSide::Two};

      Game game{strategy_bot, always_paper_bot, resolver, number_of_rounds};
      const MatchResult result = game.play();

      print_round_results(result);
      print_match_winner(result, strategy_bot, always_paper_bot);
      break;
    }
  }
}
