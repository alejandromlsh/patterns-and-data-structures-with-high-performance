# Matching engine, built one idea at a time

Six self-contained single-file steps. Each one compiles and runs on its own, adds exactly one
idea that required real thought, and asserts the new behaviour in front of you. Nothing is
elided and nothing from an earlier step is assumed to be in scope: every enum, struct, alias
and helper is reproduced in each file, which is why the later files are large.

    g++ -std=c++20 -Wall -Wextra -Werror -Wshadow -Wconversion -Wsign-conversion -o step6 MatchingEngine6.cpp
    ./step6

All six compile with zero warnings under those flags and exit 0.

| Step | The one new idea | Lines | Assertions |
|---|---|---|---|
| 1 | One side, one price. Resting and cancelling. Where the vector's swap-and-pop silently destroys time priority. | 786 | 102 |
| 2 | Two sides, and the crossing loop at a single price. Aggressor versus resting, and why the trade price is the resting order's. | 1266 | 167 |
| 3 | Many price levels. The ordered structure, the sweep across levels, and the flat-array-plus-bitmap choice against `std::map`. | 1550 | 196 |
| 4 | Time priority done properly: intrusive doubly linked list, fixed node pool, id-to-index map. Differential testing against a `std::map` oracle starts here. | 2115 | 221 |
| 5 | Order lifecycle: amend and its priority rules, GTC/IOC/FOK, market orders with protection ticks. Why FOK is a different code shape, not a flag. | 3740 | 481 |
| 6 | The compliance layer: five self-trade-prevention policies, sequencing with `seq` and `cause_seq`, and an invariant checker with 27 named violations each proven by deliberate corruption. | 6406 | 1025 |

Read the header comment of each file first. It states what problem the previous step could
not solve, what mechanism is introduced and why it is unavoidable, what is deliberately still
missing, and whether the previous step's simpler approach was **wrong** or merely
**narrower**. Those answers are the point of the series:

- 1 to 2: narrower.
- 2 to 3: narrower, with one honest correction.
- 3 to 4: neither. Same semantics, different non-functional scope, which is why step 3 can
  serve as step 4's oracle.
- 4 to 5: narrower.
- 5 to 6: **wrong** for self-trade prevention (an engine that lets a participant trade with
  itself is not merely simpler, it is incorrect for a real venue), narrower for sequencing,
  the invariant checker, and the checked arithmetic.

Randomised sessions use a hand-rolled LCG rather than `<random>`, so any failure is
reproducible from the seed alone, and each carries non-vacuity assertions so a session that
did nothing cannot pass.

The polished multi-file version of the same design lives in `../matching_engine/`. Its
`docs/DESIGN.md` is what to narrate in the design hour; `docs/TRIAGE.md`,
`docs/INTERVIEWER_CHALLENGES.md` and `docs/MOCK_INTERVIEW.md` are the interview apparatus, and
`docs/VERIFICATION.md` holds every measured result with the honest list of what is not proven.
