# Mock Interview — Inbound Market-Data Feed Handler

**Target:** senior C++ connectivity interview, two hours: 60 minutes design and 60 minutes implementation.  
**Scope:** only the inbound market-data path: transport → sequencing → decoding → instrument mapping → Level-3 book → publication. This system applies effects already reported by an exchange. It is not a matching engine, OMS, strategy, risk system, or outbound gateway. MDF/1 is this project’s original ITCH-inspired wire format, not the NASDAQ ITCH specification.

## 1. How to use this document

Run it as a spoken drill, not as reading material. Set a 60-minute timer for the design dialogue, draw the pipeline before answering details, then set a separate 60-minute timer and write the minimal interfaces by hand. Answer each interviewer prompt aloud in 60–120 seconds; only then compare with the model answer. If an answer does not state an invariant, failure action, ownership boundary, or measurable trade-off, make it more concrete.

Use the project vocabulary exactly. The central object is `pipeline::FeedHandler`; it receives complete datagrams through `transport::DatagramSource`, validates MDF/1 with `protocol::decode_packet` and `protocol::validate_payload`, sequences with `sequence::SequenceTracker`, maps symbols through `instrument::InstrumentMap`, mutates `book::OrderBook`, and emits owning `publish::TopOfBook`, `publish::DepthSnapshot`, and `publish::BookUpdate` values to `publish::MarketDataPublisher`. A good answer distinguishes the reference implementation from a production evolution instead of pretending current code already has every optimisation.

For every recovery answer, say the rule first: **after a sequence gap, do not apply incremental updates until a snapshot has supplied a stitch point and replay has closed the gap.** For every book answer, say the rule first: **the book is a single-writer replica of exchange-reported L3 state, not an authority that matches orders.**

> **Strong-answer signal:** start with correctness, name the state transition, then discuss latency.  
> **Weak-answer trap:** leading with a data structure, CPU feature, or “lock-free” without saying what makes the resulting book trustworthy.

## 2. Minute-by-minute plan

| Time | Candidate action | Checkpoint |
|---|---|---|
| 00–03 | Restate the narrow scope; ask venue, sequencing, recovery, publication, and latency-SLO questions. | Establish that this is an incremental L3 feed consumer, not matching. |
| 03–10 | Draw the live path: `UdpMulticastReceiver`/`DatagramSource` → `FeedHandler::on_datagram` → decoder → tracker → book → publisher. | Identify source-owned datagram lifetime. |
| 10–18 | Explain packet atomicity, duplicates, gaps, and why packet sequence advances by `message_count`. | No mutation before `validate_payload`. |
| 18–28 | Draw recovery state machine: `Initialising`, `Synchronised`, `GapDetected`, `Recovering`, `Failed`. | Gap halts live application; recovery starts at `gap_from`. |
| 28–36 | Explain snapshot, `SnapshotComplete`, `stitch_sequence`, and replay. | Clear local books before authoritative snapshot. |
| 36–45 | Draw per-instrument L3 structures and publication boundary. | `OrderBook` owns nodes; published values own their data. |
| 45–54 | Discuss threads, queues, measurements, and kernel path. | One writer per book/channel; never block feed thread. |
| 54–60 | Summarise invariants and make coding assumptions explicit. | Agree a 60-minute deliverable before coding. |
| 60–65 | Write types/statuses and the wire layout/decoder boundary. | Integer ticks, fixed-width fields, no `reinterpret_cast`. |
| 65–75 | Implement packet validation, message-length prescan, and cursor loop. | Malformed packet is all-or-nothing. |
| 75–85 | Implement sequence decision and halt-on-gap gate. | Duplicate drops before mutation. |
| 85–100 | Implement a minimal L3 book: add, cancel/execute, delete, replace. | Index, aggregate, FIFO, pool accounting agree. |
| 100–110 | Wire `FeedHandler` dispatch and publishing. | Trade print does not reduce displayed book. |
| 110–116 | Write focused tests: duplicate, gap, partial execution, replacement, snapshot stitch. | Test observable state and invariants. |
| 116–120 | State omissions, production evolution, and test plan. | Leave a correct bounded core, not unfinished cleverness. |

## 3. Hour 1 — Design transcript

### Opening clarification

**1. Interviewer:** What questions do you ask before drawing anything?

**Candidate:** I would ask whether packet sequence is per channel and whether `sequence + message_count` is the next expected packet start, as `SequenceTracker::observe` assumes. I would ask whether A/B feeds contain the same sequence space, what the recovery server returns, whether `SnapshotComplete` is the authoritative snapshot-to-incremental stitch point, and what publication consumers need: top only, bounded depth, or per-order updates. I would also ask the loss policy, burst rate, instrument and resting-order capacities, and whether correctness requires an initial snapshot rather than adopting the first live packet. The reference `SequenceTracker` adopts its first packet, but its own contract notes a stricter production policy may insist on a snapshot first. **Strong signal:** translate ambiguous venue semantics into explicit assumptions. **Weak trap:** assume every venue’s replace, sequence, or snapshot semantics are identical.

**2. Interviewer:** Sketch the project’s normal packet path.

**Candidate:** `transport::DatagramSource::next` provides a complete source-owned datagram view and `DatagramMetadata`; `FeedHandler::run` forwards it to `FeedHandler::on_datagram`. `process_packet` calls `protocol::decode_packet`, then prescans with `protocol::validate_payload` before sequencing or mutation. It calls `SequenceTracker::observe`, drops a duplicate, halts on a gap, and otherwise iterates `protocol::MessageCursor` into owning `protocol::FeedMessage` values. `apply_message` defines instruments, finds a `BookSlot`, calls the relevant `OrderBook` mutator, then `publish_after_mutation` emits a `BookUpdate`, changed `TopOfBook`, and optionally `DepthSnapshot`.

**3. Interviewer:** Why use UDP multicast for live market data?

**Candidate:** UDP multicast naturally distributes one venue stream to many consumers, preserves datagram boundaries, and avoids TCP head-of-line blocking: a lost live packet does not stall later packets in the kernel. The cost is expected loss, duplication, and reordering, so application-level sequence numbers and recovery are mandatory. `UdpMulticastReceiver` uses non-blocking `recvmmsg` in batches of 32 and exposes kernel overflow separately via `transport_drops()`. UDP is therefore not “reliable enough”; it is a low-latency dissemination mechanism paired with a correctness protocol above it.

**4. Interviewer:** What happens for loss, duplicates, and a gap?

**Candidate:** A packet whose start sequence is below `next_expected` is classified as `Duplicate` and returns `Status::DuplicatePacket` before any book mutation. An exact `next_expected` packet is `InOrder`, and the tracker advances by its verified `message_count`. A higher sequence is a gap; `FeedHandler` increments `gap_events`, records missing sequence positions, calls `RecoveryController::on_gap`, marks every book stale, publishes `BookStale`, and returns `Status::SequenceGap`. Later live packets are counted as suppressed while the feed is untrusted rather than repeatedly creating new gaps.

**5. Interviewer:** Why is a gap fatal for an incremental book rather than merely a metric?

**Candidate:** Every event is a delta against the exact prior L3 state: a missed add makes a later execution look like `UnknownOrderId`; a missed cancel makes local quantity too large; a missed delete leaves phantom liquidity. Continuing across the hole can yield a structurally consistent book that is economically false. `FeedHandler::note_book_error` treats `UnknownOrderId` and `PoolExhausted` similarly, escalating them into halt-and-recover because local state is known to disagree with the venue. The correct latency trade-off is to publish stale state explicitly, not a fast fiction.

**6. Interviewer:** Where do redundant A/B feeds fit?

**Candidate:** I would give each source an independent receiver and merge them before book mutation by the same per-channel application sequence. The first copy of the next expected sequence wins; the other becomes a duplicate through the same `SequenceTracker` policy. If either feed exposes the expected packet, no recovery is required; if neither does, halt and recover. The project has `DatagramSource` and a single tracker but no A/B arbiter, so I would describe that as an adapter/ingress evolution rather than claim it exists.

**7. Interviewer:** Explain snapshot recovery and stitching precisely.

**Candidate:** On a gap, `RecoveryController::begin_recovery` requests from `gap_from()`. `FeedHandler::perform_recovery` clears every `OrderBook`, clears `order_owner_`, applies snapshot packets without advancing the incremental tracker, and waits for `MessageType::SnapshotComplete`. That message supplies `snapshot_last_sequence`; `RecoveryController::on_snapshot_complete` stores it as `stitch_sequence`. The handler calls `tracker_.resynchronise(channel, stitch_sequence + 1)`, then applies replay packets through normal sequencing; only after a complete snapshot and gap-free replay does it call `on_recovery_complete` and publish `BookRecovered` plus fresh non-stale snapshots.

**8. Interviewer:** What if the snapshot says sequence 8 and replay starts at 9, but live packets 9–20 arrived while recovering?

**Candidate:** The live packets stay suppressed; they must not race recovery and move the tracker’s expectation. Replay owns the continuity proof from 9 onward, while the live path is only a source of later duplicates until synchronization is restored. Once replay has applied through a point, production code may use buffered A/B packets or wait for the live stream at the appropriate sequence, but it needs a clear handoff rule. The reference implementation’s recovery source supplies snapshot and replay deterministically, then `tracker_.resynchronise` makes the next expected sequence explicit. **Weak trap:** merge snapshot, replay, and live deltas opportunistically without a sequence ownership rule.

**9. Interviewer:** Why is TCP recovery not “one `read` equals one message”?

**Candidate:** TCP guarantees ordered bytes, not application messages. A read can return one byte, half a MDF/1 message, several messages, or several plus a partial tail. `transport::StreamFramer` owns a bounded reassembly buffer, retains partial bytes, reads the big-endian length, emits only a complete message via `protocol::decode_message`, and compacts when necessary. `test_stream_framer.cpp` deliberately runs one byte at a time and non-message-aligned chunks; that is the test I would cite, not a happy-path socket demo.

**10. Interviewer:** What is the decoder contract?

**Candidate:** It is safe bounded parsing: bytes in, an owning `FeedMessage` out, with no allocation, locks, exceptions, or mutation of the book. `decode_packet` validates the 20-byte MDF/1 header, magic, version, maximum 2048-byte datagram, and declared payload size. `validate_payload` then ensures message headers tile the payload and match the declared count before application; that is what makes a packet all-or-nothing and makes sequence arithmetic trustworthy. Multi-byte fields use `core::byte_order::load_be*`, not a `reinterpret_cast` or packed struct overlay, avoiding alignment, aliasing, endianness, and bounds bugs.

**11. Interviewer:** Why integer ticks and no exceptions on the hot path?

**Candidate:** `Price` is a signed `int64_t` tick value and quantities are unsigned, so level keys and aggregates are deterministic; floating point would make equality and aggregation non-reproducible. Expected bad input on UDP is represented by `Status`, whose `Ok` value is zero; book and parser callers must handle `[[nodiscard]]` results. Throwing on malformed packets would add unpredictable unwinding cost and complicate partially mutated state. The contract is intentionally boring: validate first, mutate after, return a value status.

**12. Interviewer:** L3 versus L2—why retain FIFO if publication is aggregated depth?

**Candidate:** L2 has price-level quantity; L3 retains each resting order ID, side, price, and remaining quantity. Execute, cancel, delete, and replace messages address an order ID, so an L2-only book cannot correctly locate the affected quantity or verify underflow. `OrderBook` keeps `PriceLevel::head` and `tail` in an intrusive FIFO; an add appends at tail, and replacement is delete-then-add, so it loses priority under the project’s stated rule. `depth` is only the L3-to-L2 projection into `DepthSnapshot`.

**13. Interviewer:** Describe the actual L3 structures and their costs.

**Candidate:** `OrderBook` has an `unordered_map<OrderId, NodeIndex>` order index, `NodePool<OrderNode>`, descending `BidLevels` and ascending `AskLevels` maps, and a doubly linked FIFO list per `PriceLevel`. An `OrderNode` contains ID, price, quantity, side, and 32-bit `next`/`prev` indices; indices reduce node size relative to pointers and remain valid across relocation. The hot reference path costs a hash lookup for the order and an O(log L) price-level map lookup, where L is active levels. The honest caveat is that `std::map` allocates when a new level appears.

**14. Interviewer:** Why not just use a hash map of price levels?

**Candidate:** A hash map gives direct level lookup but does not give best bid, best ask, or ordered depth without an additional ordered index or a scan. The current maps make `begin()` best bid because bids are descending, and best ask because asks are ascending; depth is a straight bounded iteration. If the price range and tick are bounded, I would prefer a preallocated sparse ladder/bitmap for O(1) level access and fast best-price discovery. If levels are few and dynamic, a sorted vector can outperform a tree through locality despite O(L) insertion; the right choice follows measured price range, churn, and tail latency.

**15. Interviewer:** Explain intrusive lists versus other order containers.

**Candidate:** The project uses intrusive FIFO links in pool-owned nodes, enabling O(1) unlink by order ID once the node is found, with no allocation per order. `std::list` has simple semantics but allocates and pointer-chases per node. A vector of order indices has attractive locality but makes a middle cancel O(n), which is a poor default for cancellation-heavy feeds. The project does not use FIFO to match incoming orders; it preserves venue time priority as a faithful L3 replica and supports inspection/invariants.

**16. Interviewer:** What is your pool exhaustion policy?

**Candidate:** The `NodePool` is fixed capacity and never grows under load; `allocate` returns false, `OrderBook::add_order` returns `Status::PoolExhausted`, and `FeedHandler::note_book_error` marks the feed untrusted and triggers recovery policy. Growing a container on the critical path turns a capacity planning failure into an allocator, page-fault, and tail-latency event at peak load. I would size from session high-water metrics with margin, isolate capacity per instrument as this project does, alert long before exhaustion, and retain the bounded failure mode. **Strong signal:** say “halt/recover and alert,” never “drop just that order and continue.”

**17. Interviewer:** How do you know the book is right?

**Candidate:** First, every mutator validates fully before changing state, implementing I8: a non-`Ok` operation leaves the book unchanged. Second, `book::check_invariants` independently walks levels and FIFO nodes, verifies index membership, price/side agreement, aggregate quantities and counts, empty-level removal, linked-list shape, pool accounting, and a crossed-book signal. Third, tests cover direct book mutations, parser corruption, sequencing, recovery, end-to-end replay, and deliberate invariant corruption through test-only hooks. In production I would replay captured packets deterministically, compare checkpoints with a trusted venue reference where available, run invariant audits after recovery or periodically, and alert on unknown orders, underflow, cross, gaps, and pool pressure.

**18. Interviewer:** What is the ownership rule at publication?

**Candidate:** A `DatagramSource` span is valid only until the next `next()` call and must never cross the packet loop. A decoded `FeedMessage` owns its fixed arrays, while `TopOfBook`, `DepthSnapshot`, and `BookUpdate` are independent trivially copyable values with no pointers into `OrderBook`. `MarketDataPublisher` receives `const&` synchronously and must copy if it retains an event; `RecordingPublisher` does exactly that for tests. This copy is bounded and prevents consumers from observing a level that the producer mutates or erases on the next message.

**19. Interviewer:** Direct dispatch or SPSC ring?

**Candidate:** Direct `MarketDataPublisher` dispatch is lowest latency and simplest when the subscriber performs bounded non-blocking work; it is the project default. If a consumer can block, allocate, lock, or do I/O, it must be isolated behind `publish::SpscRing<T, Capacity>` with one producer and one consumer. The ring’s full policy drops the new event and increments `drops()` rather than stalling the feed thread and causing a kernel UDP overflow. I would make the consumer decide whether it can tolerate dropped deltas; for a state consumer, a conflated latest-snapshot policy may be more appropriate, but that is not the current ring’s behavior.

**20. Interviewer:** Event router or Disruptor?

**Candidate:** An event router is the responsibility that chooses subscribers and event kinds; `FanoutPublisher` is a simple fixed-capacity synchronous router. A ring buffer is a thread-handoff technique; `SpscRing` is deliberately not an event-routing framework. A Disruptor-style multi-stage graph may be justified for multiple consumers with independent sequence gates and carefully budgeted memory, but it introduces lifecycle, backpressure, and observability complexity. I would first partition consumers and use one clear SPSC ownership edge per consumer, because the feed must not inherit its slowest subscriber’s latency.

**21. Interviewer:** What is the threading model?

**Candidate:** The intended model is one owning feed thread per source/channel that mutates its own `OrderBook` instances; books have no internal locks. A recovery TCP operation belongs on a separate thread in production so it cannot stop UDP draining, although the demo drives recovery synchronously for deterministic testing. Readers receive published snapshots rather than querying the live book, eliminating lock contention and data races. Scale by channel sharding, RSS/flow steering, core pinning, and NUMA-local buffers—not by allowing several threads to mutate one book.

**22. Interviewer:** What if the venue sends 10× normal rate?

**Candidate:** I would first measure whether the loss is NIC, kernel queue, parser, book, or publication related. The receiver already batches with `recvmmsg`, has preallocated 2048-byte buffers, exposes `SO_RXQ_OVFL`, and can enlarge `SO_RCVBUF`; those are first-line burst controls. Then isolate the feed core, pin it and its IRQs, reserve/avoid rehashing, prevent publisher blocking, and use A/B feeds to reduce recoveries. If packets still exceed budget, reduce optional publication work, shard safely by channel, and deliberately fail stale rather than silently corrupt; kernel bypass is a measured later step.

**23. Interviewer:** What measurements matter beyond average latency?

**Candidate:** Measure receive timestamp to completion and separately decode, sequence, apply, publish, queueing, and recovery durations with consistent clocks. `FeedMetrics` already counts received/applied packets, malformed packets/messages, duplicates, gaps, missing positions, suppressions, recovery outcomes, book errors, unknown/duplicate order IDs, pool exhaustion, and publication counts; it records latency sum, samples, and max. Add fixed-bucket histograms or a low-overhead percentile sketch outside the hot mutation path, then report p50, p99, p99.9, p99.99, max, and burst/drop correlation. Averages hide the exact allocator, interrupt, cache, and scheduling outliers that matter most.

**24. Interviewer:** When are AF_XDP, DPDK, or other kernel-bypass options justified?

**Candidate:** After profiling shows that kernel/network stack cost, not parsing/book/publication, dominates the tail or prevents meeting a defined loss/latency SLO. `UdpMulticastReceiver` already reduces syscall pressure with `recvmmsg`; busy polling, IRQ/core isolation, and socket-buffer sizing are operationally simpler intermediate steps. AF_XDP or DPDK changes deployment, security, monitoring, buffer ownership, failure recovery, and debugging, so I would require a reproducible benchmark at production-like bursts and a fallback path. Kernel bypass is a tool for a demonstrated bottleneck, not a credential.

**25. Interviewer:** How do unknown messages and unknown orders differ?

**Candidate:** An unknown MDF/1 message type with a valid declared length is safely skipped by `MessageCursor` and counted in `unknown_messages`, preserving forward compatibility. An `UnknownOrderId` on execute/cancel/delete means a semantic disagreement about the local L3 state; with default configuration it is a recover-now condition. A malformed message length is worse still: framing after it is untrustworthy, so the rest of the packet is abandoned. The distinction is forward-compatible syntax versus evidence that our replicated state is wrong.

**26. Interviewer:** Why prescan a packet instead of decode-and-apply in one pass?

**Candidate:** The packet’s declared message count controls both framing validity and `next_expected = sequence + message_count`. Without `validate_payload`, a wrong count could be discovered after earlier messages had mutated the book, leaving partial application and shifting sequence space. The prescan touches only message headers in data that is likely in cache and buys atomic packet application. A more aggressive production design could stage mutations while parsing, but it must retain the same all-or-nothing guarantee.

**27. Interviewer:** What exactly does a trade message do here?

**Candidate:** `MessageType::Trade` increments `trades_observed` and may publish a `BookUpdateKind::Trade`, but it does not change `OrderBook`. The book effect arrives through exchange-reported `ExecuteOrder`, `ExecuteOrderWithPrice`, or `DeleteOrder`; applying the print as well would remove liquidity twice. I would state this explicitly because confusing prints with book deltas is a common feed-handler error. **Weak trap:** decide that a trade crosses locally resting bids and asks—that is matching-engine behavior outside scope.

**28. Interviewer:** What production improvements would you prioritize after correctness?

**Candidate:** Benchmark and remove real tails in order: non-blocking publication, direct/flat order indexing, preallocated level ladder where instrument bounds permit, batch ingress/API specialization, core/NUMA placement, and only then kernel bypass. `InstrumentMap` and the book’s `unordered_map` reserve capacity, but both remain standard-library hash maps; a start-of-day perfect hash or Robin Hood table is a plausible measured evolution. The `std::map` price-level allocation is explicitly the reference implementation’s remaining hot-path allocation. I would protect deterministic replay and the recovery proof during every optimisation.

## 4. Hour 2 — Implementation plan

If asked to code from scratch in 60 minutes, I would announce: “I will deliver a correct single-threaded core for one channel and one instrument family, with bounded storage and explicit statuses. I will leave sockets, A/B arbitration, full TCP request protocol, percentiles, and lock-free fan-out as named seams, not rushed implementations.” Then I would write this **existing project API** on the board before implementation:

```cpp
[[nodiscard]] Status protocol::decode_packet(std::span<const std::byte>, protocol::PacketView&) noexcept;
[[nodiscard]] Status protocol::validate_payload(std::span<const std::byte>, std::uint16_t) noexcept;
[[nodiscard]] Status sequence::SequenceTracker::observe(
    ChannelId, SeqNum, std::uint16_t, sequence::SequenceObservation&) noexcept;
[[nodiscard]] Status book::OrderBook::add_order(
    OrderId, Side, Price, Quantity, book::MutationResult&) noexcept;
[[nodiscard]] Status book::OrderBook::execute_order(
    OrderId, Quantity, book::MutationResult&) noexcept;
[[nodiscard]] Status book::OrderBook::cancel_order(
    OrderId, Quantity, book::MutationResult&) noexcept;
[[nodiscard]] Status book::OrderBook::delete_order(OrderId, book::MutationResult&) noexcept;
[[nodiscard]] Status book::OrderBook::replace_order(
    OrderId, OrderId, Price, Quantity, book::MutationResult&) noexcept;
[[nodiscard]] Status pipeline::FeedHandler::on_datagram(
    std::span<const std::byte>, const transport::DatagramMetadata&) noexcept;
```

**Build order.** (1) Define `Price`, `Quantity`, `OrderId`, `SeqNum`, `Side`, sentinels, and `Status`; price is integer ticks and every mutation returns `Status`. (2) Implement byte-order loads, MDF/1 header validation, and length-only `validate_payload`; do not write `reinterpret_cast` over network bytes. (3) Implement `MessageCursor`, then `SequenceTracker::observe`: first/in-order applies, duplicate drops, higher sequence reports a gap without advancing expectation. (4) Implement `OrderNode`, `PriceLevel`, `NodePool`, ID index, bid/ask maps, and the five book mutations with validate-before-mutate ordering. (5) Implement dispatch in `FeedHandler`: decode/prescan → sequence decision → lookup → mutate → publish. (6) Add recovery state and snapshot stitching if time remains; the correct temporary behavior is halt and return `Status::RecoveryUnavailable`, never resume unsafely.

**Explicit stubs to announce.** I would use `publish::NullPublisher` or a test `RecordingPublisher` rather than code a production consumer. I would test live ingress using `transport::FakeDatagramSource` and binary packets from `protocol::PacketBuilder`, not hand-written structs. I would use `sequence::FakeRecoverySource` to demonstrate a snapshot plus replay; `adapters::UdpMulticastReceiver`, `adapters::TcpRecoveryClient`, `StreamFramer`, A/B merge, hardware timestamping, and `SpscRing` are integration/evolution work. I would state that `OrderBook::depth` publication is capped by `publish::kMaxDepthLevels` and that the reference `std::map` price levels are not the final zero-allocation layout.

**Tests to write first.** A duplicate packet must leave `live_orders()` unchanged. A gap must leave the delete/add after the gap unapplied and return stale publication. Partial execution/cancel must reduce both node quantity and level aggregate; full execution/cancel must unlink, erase the index, and return the pool slot. Replace must reject an existing new ID without changing the old order, and a successful replace joins the new level’s FIFO tail. A recovery test should build a snapshot ending at sequence 8, send `SnapshotComplete(8)`, replay sequence 9, then verify incremental sequence 10 resumes—exactly the shape exercised by `apps/demo_replay.cpp`.

## 5. Hostile / trap questions

1. **“Why not keep applying packets and fix the book later?”** Because every later delta has an unknown base state. Mark stale, suppress increments, and recover; `FeedHandler` does not trade availability for fictional depth.
2. **“A duplicate execution is harmless if quantity cannot go below zero, right?”** No. It is either a second decrement or an underflow; both violate the replica. Drop duplicates before dispatch through `SequenceTracker`.
3. **“Why not ignore unknown order IDs?”** They indicate a missed add, duplicate delete, or semantic mismatch. `UnknownOrderId` is counted and normally escalates to recovery.
4. **“Why copy a depth snapshot? Zero-copy is faster.”** A pointer into `OrderBook` becomes invalid or changes under the next mutation and is unsafe across threads. `DepthSnapshot` bounds the copy and owns its data.
5. **“Why not lock the book for readers?”** Readers should consume publications. A lock inserts contention and priority inversion into the only mutation path that must remain predictable.
6. **“Why sequence packets by `message_count`, not plus one?”** MDF/1 packet sequence is the first covered sequence number; next expected is `sequence + message_count`. The prescan validates that count before it is trusted.
7. **“Why not accept a short TCP read as end of message?”** TCP has no message boundary. `StreamFramer` retains the partial tail until the declared length is buffered.
8. **“Why is `std::map` acceptable if it allocates?”** It is an honest reference trade-off: ordered depth and simple correctness. A measured production path can use a preallocated ladder or sorted array; pretending allocations do not exist is worse.
9. **“Can a crossed book be structurally valid?”** Yes. `check_invariants` treats `CrossedBook` as a data-quality signal while `structurally_sound()` can remain true. Investigate missed/misapplied data and recovery state.
10. **“Should a trade print mutate depth?”** No; it is observational here. The execution/delete feed messages provide the book effect.
11. **“If your SPSC ring fills, why not block briefly?”** Blocking the feed thread converts one slow consumer into UDP kernel drops and a feed-wide recovery. The current ring drops newest and counts it.
12. **“Can I add a new instrument definition during recovery?”** The current `InstrumentMap::define` reports a duplicate; `FeedHandler::define_instrument` treats it as non-escalating. Venue semantics decide whether definitions need an idempotent refresh design.

## 6. Behavioural and motivation questions

**Why connectivity rather than strategy or matching?** *Skeleton:* “I like turning imperfect external reality into a deterministic local contract. The work rewards precise reasoning about byte ownership, failure states, and performance tails. This feed-handler project is appealing because correctness is demonstrable through replay, invariants, and recovery rather than asserted vaguely. I am motivated by building a platform that lets other teams trust a clearly labelled, measured market view.”

**Describe a time you chose correctness over a quick performance win.** *Skeleton:* context with an unsafe zero-copy/cache/shortcut; explain the ownership or ordering failure you identified; describe the bounded safe design and measurement; quantify outcome; state what you learned. Tie it to `PacketView` lifetime or all-or-nothing `validate_payload`, not generic “quality.”

**How do you handle an incident during a volatile market open?** *Skeleton:* freeze unsafe output or label stale, protect loss evidence, separate transport drops from sequence gaps, use deterministic capture/replay, communicate impact and next update, recover by defined state machine, then write prevention actions. Do not claim to “restart until it works.”

**How do you work with hardware/network specialists?** *Skeleton:* share a reproducible packet-rate profile, timestamps, CPU/IRQ/NUMA assumptions, loss counters, and a concrete SLO. Ask for an experiment such as larger `SO_RCVBUF`, RSS steering, or a bypass comparison; preserve application-level sequencing and recovery as the correctness boundary.

## 7. Questions to ask the interviewer

1. Is the live sequence per multicast channel, per packet, or per message, and does a packet’s count participate in sequence arithmetic?
2. What are the A/B arbitration and late-packet rules, and is recovery multicast, TCP, or a separate snapshot service?
3. What does a snapshot’s sequence field mean exactly, and what is the prescribed stitch/handoff protocol?
4. Which feed message types mutate displayed state versus report trades or status only?
5. What are peak packets/s, messages/s, largest packet, instruments, order counts, and burst profile?
6. What is the stale-data contract for downstream consumers? Do they receive a flag, an explicit reset, or no data at all?
7. Where is time measured: NIC hardware timestamp, kernel timestamp, user-space receive, parsed event, or publication?
8. Which tail percentile and loss budget define success, and what production data has shown to be the bottleneck?
9. How are receiver cores, NIC queues, IRQs, and NUMA placement managed today?
10. Which correctness properties are continuously replay-tested, fuzzed, or compared with venue snapshots?

## 8. One-page cheat sheet

### Invariants and recovery rule

- `OrderBook` I1–I8: every live ID appears exactly once; node and level agree on price/side; level quantity/count equal members; empty levels are erased; best prices come from non-empty levels; live quantity is positive; FIFO links are sound; any non-`Ok` mutation is no-op.
- `NodePool::in_use()` must equal `OrderBook::orders().size()`; the checker also detects broken links, wrong aggregates, and an order index mismatch.
- Datagram spans are borrowed until the next source call; `FeedMessage` and published events own their data.
- A duplicate is dropped before mutation. A gap, unknown order, or pool exhaustion means the book is untrusted; publish stale, suppress incremental flow, recover.
- Snapshot recovery clears local books and `order_owner_`; `SnapshotComplete` supplies `stitch_sequence`; resynchronise to stitch + 1; replay must be gap-free before marking recovered.

### Numbers worth knowing (orders of magnitude; validate on target hardware)

- L1 cache hit: roughly 1 ns; L2: a few ns; last-level cache: roughly 10–50 ns; DRAM: roughly 70–150 ns or more.
- A modern syscall is commonly hundreds of ns to a few µs depending on mitigation, contention, and work; a context switch is commonly low single-digit µs or worse under load. Treat both as tail-risk, not constants.
- Standard Ethernet MTU is 1500 bytes; IPv4/UDP payload is commonly about 1472 bytes. MDF/1 bounds a datagram at 2048 bytes; jumbo frames require an explicit end-to-end decision.
- Sustained market-data rates can be hundreds of thousands to millions of messages/s, with short bursts materially higher. Measure packets/s separately because packet batching changes syscall pressure.
- `UdpMulticastReceiver::kBatchSize` is 32 and its datagram capacity is 2048. `publish::kMaxDepthLevels` is 8; an SPSC ring of N slots has N−1 usable entries.

### Five sentences to say perfectly

1. “This is a single-writer replica of exchange-reported L3 state; it never decides that orders match.”
2. “A sequence gap makes every later delta ambiguous, so I halt application, publish stale state, and recover rather than continue on a false book.”
3. “I validate the entire packet framing before mutation because the packet’s message count controls both atomicity and the next expected sequence.”
4. “UDP gives complete datagrams but not reliability; TCP gives reliable ordered bytes but not message boundaries, so the two paths need different correctness machinery.”
5. “Published snapshots own their data; no consumer receives a pointer into a mutable order book or a receive buffer.”
