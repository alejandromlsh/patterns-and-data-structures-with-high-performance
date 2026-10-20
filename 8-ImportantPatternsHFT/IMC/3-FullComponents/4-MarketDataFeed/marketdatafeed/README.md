# market_data_feed

A C++23 study project for a low-latency **market-data connectivity** design-and-implementation
interview: the inbound path from an exchange multicast feed to a reconstructed L3 order book and
its published top-of-book and depth views.

It is built to be *defensible in an interview*, not to be a product: every module boundary, every
data-structure choice and every deliberate omission has a written justification, and the whole
thing compiles and passes its tests without touching a socket, a thread or the wall clock.

---

## Scope

```
exchange market-data transport
  -> packet / datagram handling
    -> sequence validation
      -> binary decoding
        -> normalized events
          -> instrument mapping
            -> L3 order-book reconstruction
              -> top-of-book / depth publication
```

### What this project deliberately does NOT implement

**No matching engine. No OMS. No strategy. No risk engine. No outbound order gateway.**

This is not an omission for lack of time — it is the definition of the component. A market-data
feed handler **reconstructs local state from events the exchange has already published**. The
matching decision happens exchange-side, before the message is ever written to the wire.

Concretely, this project applies the exchange-reported **adds, cancels, deletes, replaces and
execution effects** to its local book. **It never decides which orders should match.** When an
execution message arrives, the matching already happened at the venue; the feed's only job is to
reduce or remove the named resting order and recompute the affected level. Conflating the two is
the single most common conceptual error in this interview, and the boundary is restated in the
header of every file that touches the book.

The book is **L3**: it stores individual resting orders (id, side, price, remaining quantity, FIFO
position) *and* the aggregated per-level state derived from them. L2 keeps only the aggregate; L3
is what makes queue position knowable, and is also what makes order-id lookup mandatory, because
cancel/execute/delete/replace messages identify an order by id and carry neither price nor side.

---

## Three tiers, kept honest

| Tier | What it is | Status |
| --- | --- | --- |
| 1 | Deterministic in-memory reference implementation | Fully implemented and tested |
| 2 | Linux networking adapters (ordinary sockets) | Implemented, compiled, **not required to run the demo or the tests** |
| 3 | Production evolutions (kernel bypass, sparse ladders, sharding, …) | **Documented and argued, not implemented** |

Tier 1 is the specification of behaviour. Tier 2 shows the syscalls are understood. Tier 3 is the
roadmap, with the measurement that would justify each step. See
[`docs/diagrams/png/07_reference_vs_production.png`](docs/diagrams/png/07_reference_vs_production.png)
for the full three-column breakdown.

---

## Build, test, run

Requirements: **CMake ≥ 3.20**, **GCC ≥ 13** (developed and verified on GCC 15.2), Linux.
No third-party dependencies — the test framework is a 120-line header in `tests/`.

```bash
# configure
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo

# build library, demo and all 11 test binaries
cmake --build build -j

# run the full test suite
ctest --test-dir build --output-on-failure

# run the demo
./build/mdfeed_demo
```

Strict mode, which is how it is expected to be checked:

```bash
cmake -S . -B build -DMDFEED_WERROR=ON && cmake --build build -j
```

Useful options:

| Option | Default | Effect |
| --- | --- | --- |
| `MDFEED_WERROR` | `OFF` | Adds `-Werror` to the already strict warning set |
| `MDFEED_BUILD_LINUX_ADAPTERS` | `ON` (Linux only) | Builds the `mdfeed_linux` adapter library |

Turning the adapters off changes nothing about the demo or the tests. That is the point.

### What the demo shows

`mdfeed_demo` replays a scripted session through a fake datagram source in five phases:

1. instrument definition and a clean incremental burst, publishing top-of-book and depth;
2. a duplicate packet, dropped without double-applying;
3. a sequence gap, which **halts** incremental application and marks the book untrusted;
4. recovery through a fake TCP source: snapshot, `SnapshotComplete`, replay, stitch;
5. resumed incremental processing, ending with a metrics block whose packet-accounting identity
   (`received == applied + duplicates + gaps + malformed + suppressed`) is checked and printed.

---

## Layout

```
market_data_feed/
├── CMakeLists.txt
├── README.md
├── include/mdfeed/
│   ├── core/            types, status codes, endian helpers, clock abstraction
│   ├── protocol/        wire format, decoder, test packet builder
│   ├── transport/       source interfaces, fakes, TCP stream framer
│   ├── instrument/      venue id -> dense index mapping
│   ├── sequence/        sequence tracker, recovery controller + fake source
│   ├── book/            node pool, L3 order book, invariant checker
│   ├── publish/         published value types, publisher interfaces, SPSC ring
│   ├── metrics/         counters
│   └── pipeline/        FeedHandler: the composition root
├── src/                 out-of-line implementations, mirroring include/
├── adapters/linux/      UDP multicast receiver, TCP recovery client (optional)
├── apps/demo_replay.cpp runnable demo
├── tests/               11 suites, 123 cases, no network, no threads except one ring test
└── docs/
    ├── DESIGN_GUIDE.md
    ├── MOCK_INTERVIEW.md
    ├── INTERVIEW_IMPLEMENTATION_SCOPE.md
    └── diagrams/        generate_diagrams.py + png/
```

### Module guide

| Module | Why it exists | Key types |
| --- | --- | --- |
| `core` | Vocabulary shared by everything: integer domain types, an explicit `Status` enum instead of hot-path exceptions, endian helpers, and a `Clock` interface so time is injectable | `Price`, `Quantity`, `OrderId`, `Status`, `ManualClock` |
| `protocol` | Turns bytes into validated, typed messages. Isolated so the wire format can change without touching the book | `PacketHeader`, `decode_packet`, `validate_payload`, `MessageCursor`, `PacketBuilder` |
| `transport` | Interfaces for "where bytes come from", so the pipeline never knows whether it is reading a socket or a vector. Also holds the TCP framer, because framing is a transport problem, not a protocol one | `DatagramSource`, `ByteStreamSource`, `FakeDatagramSource`, `StreamFramer` |
| `instrument` | Maps sparse venue instrument ids to dense indices, and owns per-instrument reference data and trading state | `InstrumentMap`, `InstrumentInfo` |
| `sequence` | Decides whether a packet is in-order, a duplicate or a gap, and owns the recovery state machine. Separate from decoding because it is a *policy* decision, not a parsing one | `SequenceTracker`, `RecoveryController`, `FeedState`, `FakeRecoverySource` |
| `book` | The L3 book, its fixed-capacity node pool, and an independent invariant checker used as a test oracle | `OrderBook`, `OrderNode`, `PriceLevel`, `NodePool`, `check_invariants` |
| `publish` | Small copyable value types that cross the ownership boundary, plus publisher interfaces and an optional bounded SPSC ring | `TopOfBook`, `DepthSnapshot`, `BookUpdate`, `MarketDataPublisher`, `SpscRing` |
| `metrics` | Plain counters, single-writer, with a packet-accounting identity that makes silent drops impossible to hide | `FeedMetrics` |
| `pipeline` | The composition root: wires transport, decoding, sequencing, recovery, book and publication into one owner with one thread | `FeedHandler`, `FeedHandlerConfig` |

Every major file opens with a documentation block stating its purpose, responsibility boundaries,
ownership, concurrency model, hot-path status, allocation behaviour, key invariants and the design
alternatives that were rejected. `using namespace` appears nowhere in the project.

---

## The five rules the code is built around

1. **Never continue an incremental L3 book across an unreconciled sequence gap.** The missing
   packets may have carried the add for an order a later execute references, or the delete for an
   order still resting locally. A visibly stale book is recoverable; a quietly wrong one is not.
2. **A packet is applied all-or-nothing.** Headers and message boundaries are prescanned
   (`protocol::validate_payload`) before anything mutates the book, so a malformed packet can never
   leave half its messages applied.
3. **No floating point anywhere near a price.** Prices are integer ticks with a per-instrument
   scale; comparison and aggregation are exact.
4. **No unsafe `reinterpret_cast` decoding.** Fields are loaded byte-by-byte through explicit
   big-endian helpers, so alignment and endianness are correct by construction rather than by luck.
5. **Never expose a reference into mutable book internals across an ownership boundary.** Published
   types are small fixed-size values. A `const OrderNode&` would dangle as soon as that order is
   executed and its pool slot reused.

---

## Diagrams

Source: [`docs/diagrams/generate_diagrams.py`](docs/diagrams/generate_diagrams.py)
(matplotlib; deterministic, no `dot` needed). Regenerate with:

```bash
python3 docs/diagrams/generate_diagrams.py
```

| # | File | Shows |
| --- | --- | --- |
| 1 | `01_end_to_end_architecture.png` | The whole inbound segment and the out-of-scope boundary |
| 2 | `02_udp_live_tcp_recovery.png` | UDP live path vs TCP recovery path, and why neither substitutes for the other |
| 3 | `03_packet_to_book_lifecycle.png` | One datagram through all eight steps, with every rejection path |
| 4 | `04_gap_recovery_state_machine.png` | `Initialising / Synchronised / GapDetected / Recovering / Failed` |
| 5 | `05_l3_data_model.png` | Order index, node pool, price levels, FIFO chains, invariants |
| 6 | `06_threading_ownership.png` | Single-writer model, what crosses the boundary, router vs Disruptor |
| 7 | `07_reference_vs_production.png` | Tier 1 / Tier 2 / Tier 3 side by side |

---

## Tests

11 suites, 123 cases, all deterministic:

| Suite | Covers |
| --- | --- |
| `test_byte_order` | Endian round-trips, unaligned loads, boundary values |
| `test_decoder` | Valid and malformed packets: bad magic, bad version, truncation, length mismatch, message-count mismatch, unknown types |
| `test_sequence_tracker` | First packet, in-order, duplicates, gaps, missing-count arithmetic, resynchronisation |
| `test_stream_framer` | Byte-at-a-time delivery, coalesced messages, partial reads, oversized frames, reset |
| `test_instrument_map` | Definition, duplicates, dense indices, capacity, trading state |
| `test_node_pool` | Allocation, exhaustion, LIFO reuse, high-water mark |
| `test_spsc_ring` | Wraparound, full-drop accounting, two-thread producer/consumer |
| `test_order_book` | Add, execute (partial and full), cancel, delete, replace, FIFO order, TOB, aggregated depth, order lookup, error statuses |
| `test_book_invariants` | Every invariant flag, proven by deliberately corrupting a book through test-only hooks |
| `test_recovery` | State machine transitions, snapshot + replay stitching, attempt limits, timeouts, unavailable source |
| `test_end_to_end` | Full replay from a fake UDP source to publication: definitions, all mutations, duplicates, gaps, halting, recovery, resumption, publication contents |

Fake sources, a `ManualClock` and a recording publisher throughout. **No live socket is a
dependency of any correctness test**, and the only thread in the suite is the deliberate two-thread
SPSC ring test.

---

## Documentation

| Document | What it is for |
| --- | --- |
| [`docs/DESIGN_GUIDE.md`](docs/DESIGN_GUIDE.md) | The main study text (~11,600 words): scope, clarifying questions, every module, transport internals, protocol design, recovery, book evolution ladder, publication, measurement, testing, a 60-minute coding plan, production evolution, common mistakes, glossary |
| [`docs/MOCK_INTERVIEW.md`](docs/MOCK_INTERVIEW.md) | A transcript-style two-hour mock: 28 design questions with model answers, hostile follow-ups, behavioural questions, and a one-page cheat sheet |
| [`docs/INTERVIEW_IMPLEMENTATION_SCOPE.md`](docs/INTERVIEW_IMPLEMENTATION_SCOPE.md) | What to actually build in 45, 60 and 90 minutes, with time boxes, minimal APIs, and what to declare and skip |

---

## A note on the protocol

The wire format in `include/mdfeed/protocol/wire_format.hpp` is an **original binary protocol
designed for this project**, structurally inspired by the general shape of exchange protocols like
ITCH: a small fixed packet header, then a sequence of length-prefixed, single-character-typed
messages of fixed width, big-endian, integer-priced.

It is **not** the NASDAQ ITCH specification, it does not reproduce any real venue's message
definitions or specification text, and no field layout here should be treated as documentation of
any real feed.
