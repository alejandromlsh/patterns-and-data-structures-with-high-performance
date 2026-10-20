# Rock Paper Scissors 

A C++ implementation of a Rock Paper Scissors match for two players.

Supported modes:

- Human vs Human
- Human vs Bot
- Bot vs Bot
- A caller-selected positive number of rounds

## Build and test

Requirements:

- CMake 3.15
- Tested with GCC-14

The project uses C++23 and `std::unreachable`. It has been tested in GCC14 but according to documentation GCC13 would work as well.

```bash
cmake -S . -B build -DCMAKE_CXX_COMPILER=g++-14
cmake --build build
./build/rps_game
```

Run the tests:

```bash
cd build/
ctest --output-on-failure
```

## Rules

- Paper beats rock
- Rock beats scissors
- Scissors beat paper
- Equal moves result in a draw

A match has a fixed number of rounds. The player with the most round wins wins the match. If both players win the same number of rounds, the match is a draw.

## Design

### Core model

`Move`, `Outcome`, `RoundResult`, and `MatchResult` are small value types that represent the game state and results.

`RoundResult` stores a round from the game's perspective: Player One's move, Player Two's move, and the outcome.

`PlayerRoundView` stores the same result from one player's perspective: its own move and the opponent's move. This allows strategies to work correctly whether the bot is Player One or Player Two.

### Game and rules

`Game` runs a fixed number of rounds. It asks both players for their moves, delegates the outcome to an `IRoundResolver`, notifies both players of the completed round, and returns the complete `MatchResult`.

`IRoundResolver` separates match flow from game rules. `ClassicRPSRoundResolver` implements the standard Paper Scissors Rock rules. Another ruleset can be added by implementing the same interface. For example PSR and Spock

### Players and strategies

`IPlayer` is the interface used by `Game`.

- `HumanPlayer` reads and validates moves from standard input.
- `BotPlayer` delegates move selection to an `IStrategy`.

`IStrategy` represents a bot decision policy. The included strategies are:

- `AlwaysPaperStrategy`, which always selects paper.
- `CounterStrategy`, which opens with rock and then selects the move that beats the opponent's previous move.

Strategies receive an `std::optional<PlayerRoundView>`. Before the first round there is no previous result, so `std::optional` represents that state directly without a sentinel value.

`BotPlayer` receives a `PlayerSide` and converts the game-level `RoundResult` into a player-relative `PlayerRoundView`. A strategy therefore does not need to know whether it controls Player One or Player Two.

### Ownership

`Game` holds non-owning references to two players and a resolver. `BotPlayer` holds a non-owning reference to its strategy.

The objects are created in `main` and remain alive for the duration of the game, so shared ownership or heap allocation is not needed.

## Testing

The tests use deterministic `IPlayer` test doubles instead of console input. They cover:

- Standard round outcomes
- Match winner calculation
- Drawn matches
- Rejection of zero rounds
- Bot strategy behaviour before and after observing a round

## Extensions

- Add a player type by implementing `IPlayer`
- Add a bot behaviour by implementing `IStrategy`
- Add a rule variant by implementing `IRoundResolver`
