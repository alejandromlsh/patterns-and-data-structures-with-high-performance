#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "Domain.hpp"

namespace rps {

class IStrategy;

class IPlayer {
 public:
  virtual ~IPlayer() = default;

  [[nodiscard]] virtual std::string_view name() const noexcept = 0;

  [[nodiscard]] virtual Move choose_move() = 0;

  virtual void observe(const RoundResult& round_result) = 0;  // for ai
};

class HumanPlayer final : public IPlayer {
 public:
  explicit HumanPlayer(std::string name);

  [[nodiscard]] std::string_view name() const noexcept override;

  [[nodiscard]] Move choose_move() override;

  void observe(const RoundResult&) override {}

 private:
  [[nodiscard]] std::optional<Move> parse_move(std::string& input) const;

  std::string name_;
};

class BotPlayer final : public IPlayer {
 public:
  explicit BotPlayer(std::string name, const IStrategy& strategy, PlayerSide side);

  [[nodiscard]] std::string_view name() const noexcept override;

  [[nodiscard]] Move choose_move() override;

  void observe(const RoundResult& round_result) override;

 private:
  std::string name_;
  const IStrategy& strategy_;
  std::optional<PlayerRoundView> previous_round_;
  PlayerSide side_;
};

}  // namespace rps
