#include <cassert>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "Game.hpp"
#include "Player.hpp"
#include "RoundResolver.hpp"
#include "Strategy.hpp"

namespace {

class ScriptedPlayer final : public rps::IPlayer {
 public:
  ScriptedPlayer(std::string_view player_name, std::vector<rps::Move> moves)
      : name_{player_name}, moves_{std::move(moves)} {}

  [[nodiscard]] std::string_view name() const noexcept override { return name_; }

  [[nodiscard]] rps::Move choose_move() override {
    assert(next_move_ < moves_.size());
    return moves_[next_move_++];
  }

  void observe(const rps::RoundResult& round_result) override {
    observed_rounds_.push_back(round_result);
  }

  [[nodiscard]] const std::vector<rps::RoundResult>& observed_rounds() const noexcept {
    return observed_rounds_;
  }

 private:
  std::string_view name_;
  std::vector<rps::Move> moves_;
  std::size_t next_move_{0};
  std::vector<rps::RoundResult> observed_rounds_;
};

void test_classic_rules() {
  rps::ClassicRPSRoundResolver resolver;

  assert(resolver.resolve(rps::Move::Rock, rps::Move::Scissors) == rps::Outcome::PlayerOneWins);
  assert(resolver.resolve(rps::Move::Paper, rps::Move::Rock) == rps::Outcome::PlayerOneWins);
  assert(resolver.resolve(rps::Move::Scissors, rps::Move::Paper) == rps::Outcome::PlayerOneWins);

  assert(resolver.resolve(rps::Move::Scissors, rps::Move::Rock) == rps::Outcome::PlayerTwoWins);
  assert(resolver.resolve(rps::Move::Rock, rps::Move::Rock) == rps::Outcome::Draw);
}

void test_game_aggregates_rounds_and_notifies_players() {
  rps::ClassicRPSRoundResolver resolver;

  ScriptedPlayer first{"first", {rps::Move::Rock, rps::Move::Paper, rps::Move::Scissors}};
  ScriptedPlayer second{"second", {rps::Move::Scissors, rps::Move::Rock, rps::Move::Scissors}};

  rps::Game game{first, second, resolver, 3};
  const rps::MatchResult result = game.play();

  assert(result.round_results.size() == 3);
  assert(result.winner == rps::MatchWinner::PlayerOneWins);
  assert(first.observed_rounds().size() == 3);
  assert(second.observed_rounds().size() == 3);
}

void test_drawn_match() {
  rps::ClassicRPSRoundResolver resolver;

  ScriptedPlayer first{"first", {rps::Move::Rock, rps::Move::Paper}};
  ScriptedPlayer second{"second", {rps::Move::Scissors, rps::Move::Scissors}};

  rps::Game game{first, second, resolver, 2};
  const rps::MatchResult result = game.play();

  assert(result.winner == rps::MatchWinner::Draw);
}

void test_zero_rounds_are_rejected() {
  rps::ClassicRPSRoundResolver resolver;
  ScriptedPlayer first{"first", {rps::Move::Rock}};
  ScriptedPlayer second{"second", {rps::Move::Scissors}};

  bool thrown = false;

  try {
    [[maybe_unused]] rps::Game game{first, second, resolver, 0};
  } catch (const std::invalid_argument&) {
    thrown = true;
  }

  assert(thrown);
}

void test_counter_strategy_uses_opponent_history() {
  rps::CounterStrategy strategy;
  rps::BotPlayer bot{"counter", strategy, rps::PlayerSide::Two};

  assert(bot.choose_move() == rps::Move::Rock);

  bot.observe({
      .move_player_one = rps::Move::Rock,
      .move_player_two = rps::Move::Scissors,
      .outcome = rps::Outcome::PlayerOneWins,
  });

  // Bot is Player Two. Its opponent was Player One, who selected Rock.
  // The appropriate counter is Paper.
  assert(bot.choose_move() == rps::Move::Paper);
}

}  // namespace

int main() {
  test_classic_rules();
  test_game_aggregates_rounds_and_notifies_players();
  test_drawn_match();
  test_zero_rounds_are_rejected();
  test_counter_strategy_uses_opponent_history();
}