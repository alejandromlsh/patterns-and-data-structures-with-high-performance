# IMC Market-Data Connectivity Interview: Implementation Scope

## 1. How to use this document

Use this as an execution plan for a live C++ round, not as a catalogue of every production feature. First identify the requested time budget—45, 60, or 90 minutes—then build only that vertical slice in the listed order. Announce the boundary before writing code: this is an **inbound market-data feed handler**. It consumes exchange-reported events, validates and sequences them, reconstructs a local Level-3 book, and publishes top-of-book or aggregated depth. It is not a matching engine, OMS, strategy, risk engine, order-entry system, or outbound gateway. In particular, `execute_order` applies an execution the venue has already reported; it never selects two orders that should match.

Read the repository in this order before practising. Start with `include/mdfeed/pipeline/feed_handler.hpp` and `src/pipeline/feed_handler.cpp`: they show the intended chain from `DatagramSource` through `FeedHandler::on_datagram` to `MarketDataPublisher`. Read `include/mdfeed/core/types.hpp` and `include/mdfeed/core/status.hpp` next: prices are `Price` integer ticks and failure is a `Status`, not an exception. Then read `protocol/decoder.hpp`, `protocol/wire_format.hpp`, and `src/protocol/decoder.cpp`; MDF/1 is an original ITCH-inspired format, not NASDAQ ITCH. Read `sequence/sequence_tracker.hpp`, `sequence/recovery_controller.hpp`, `book/order_book.hpp`, `instrument/instrument_map.hpp`, `publish/market_data_events.hpp`, and `metrics/counters.hpp` last. The runnable target is `apps/demo_replay.cpp`; the test names in `CMakeLists.txt` are the intended unit boundaries.

Apply one triage rule throughout: **build the correctness skeleton first; then add the one performance idea you can defend.** The skeleton is bounded decoding, duplicate/gap policy, all-or-nothing book mutation, and an owning publication value. The defensible performance idea is usually a fixed-capacity `NodePool<OrderNode>` in the 60-minute scope—not a framework. State its cost and limitation: it removes order-node allocation but the reference `OrderBook` still uses allocating `std::map` price levels. Do not claim a latency number that you have not measured.

Keep the test harness deterministic. Use `protocol::PacketBuilder`, `transport::FakeDatagramSource`, `ManualClock`, `sequence::FakeRecoverySource`, and `publish::RecordingPublisher`, as `test_end_to_end.cpp` and `apps/demo_replay.cpp` do. The Linux UDP/TCP adapters are deliberately not needed for correctness. Never retain the `std::span<const std::byte>` returned by `DatagramSource::next`.

## 2. 45-minute scope — a correct incremental vertical slice

### Target and time boxes

Deliver one instrument definition, adds, cancels/deletes, executions, integer-price top-of-book, and duplicate suppression. This is the smallest credible end-to-end answer.

| Minutes | Build now |
|---:|---|
| 0–3 | State scope, draw the data path, write the six API lines in section 6. |
| 3–8 | Define scalar vocabulary and `Status`; establish `Price` as `std::int64_t` ticks and `Quantity` as `std::uint64_t`. |
| 8–14 | Decode and validate the packet envelope using `protocol::decode_packet` and `protocol::validate_payload`. |
| 14–19 | Walk messages with `protocol::MessageCursor`; support `InstrumentDefinition`, `AddOrder`, `CancelOrder`, `DeleteOrder`, and `ExecuteOrder`. Skip safely over an `UnknownMessageType`. |
| 19–25 | Define instruments through `instrument::InstrumentMap::define`; reject an unknown instrument rather than creating a book. |
| 25–34 | Implement a one-instrument `book::OrderBook` mutation path and `top_of_book`. Use the real `add_order`, `cancel_order`, `delete_order`, and `execute_order` signatures. |
| 34–39 | Add packet sequencing with a simple exact-next check or `sequence::SequenceTracker`; drop duplicates before mutation. |
| 39–43 | Publish an owning `publish::TopOfBook` through `publish::MarketDataPublisher::on_top_of_book`. |
| 43–45 | Write four tests, compile the narrow target, state omissions precisely. |

### Minimal API and invariants

Keep the externally visible shape close to the repository. Do not manufacture a generic event hierarchy. The actual target vocabulary is `protocol::FeedMessage`, `book::MutationResult`, `publish::TopOfBook`, and `Status`. The following are the real `mdfeed::pipeline::FeedHandler` entry points and private application seam; write them in the class declaration, not as free functions.

```cpp
#include <cstddef>
#include <span>

#include "mdfeed/book/order_book.hpp"
#include "mdfeed/core/status.hpp"
#include "mdfeed/protocol/decoder.hpp"
#include "mdfeed/publish/publisher.hpp"
#include "mdfeed/sequence/sequence_tracker.hpp"

[[nodiscard]] mdfeed::Status on_datagram(
    std::span<const std::byte> datagram,
    const mdfeed::transport::DatagramMetadata& meta) noexcept;

[[nodiscard]] mdfeed::Status apply_message(
    const mdfeed::protocol::FeedMessage& message,
    mdfeed::SeqNum sequence,
    bool snapshot_phase) noexcept;
```

Write the envelope sequence in this order: `decode_packet`, `validate_payload`, `tracker.observe`, then `MessageCursor::next`. Do not decode by casting bytes to a packet struct. Use the project’s bounds-checked `byte_order::load_be16`, `load_be32`, `load_be64`, and `load_be_i64` underneath the decoder; do not use `reinterpret_cast`. Return a concrete `Status` for malformed input and leave state alone.

The following excerpt is the `AddOrder` branch inside the real `FeedHandler::apply_message`. It uses only real APIs and integer prices. Keep the remaining message branches just as narrow until this one works.

```cpp
case mdfeed::protocol::MessageType::AddOrder: {
    BookSlot* slot = slot_for_instrument(msg.instrument);
    if (slot == nullptr) {
        return mdfeed::Status::UnknownInstrument;
    }
    mdfeed::book::MutationResult result{};
    const mdfeed::Status status = slot->book->add_order(
        msg.order_id, msg.side, msg.price, msg.quantity, result);
    if (status != mdfeed::Status::Ok) {
        note_book_error(status);
        return status;
    }
    publish_after_mutation(*slot, msg, result,
                           mdfeed::publish::BookUpdateKind::OrderAdded,
                           sequence);
    return mdfeed::Status::Ok;
}
```

Assert these invariants as you work.

* Validate the complete packet before mutating the book. `validate_payload` must agree with `PacketHeader::message_count`; otherwise no message is applied.
* Each live `OrderId` occurs once. A `DuplicateOrderId`, `UnknownOrderId`, `ZeroQuantity`, `QuantityUnderflow`, or `InvalidPrice` leaves the book unchanged.
* At a price level, aggregate quantity equals the sum of live order quantities; best bid is the largest bid and best ask is the smallest ask.
* A packet is applied at most once. A `SequenceOutcome::Duplicate` returns `Status::DuplicatePacket` before `apply_message`.
* Publication happens after a successful mutation and copies data into `TopOfBook`; it does not expose a pointer into `OrderBook`.

### Four tests to write

Use the patterns in `test_decoder.cpp`, `test_order_book.cpp`, `test_sequence_tracker.cpp`, and `test_end_to_end.cpp`.

1. **Valid definition then add:** build packets with `PacketBuilder::add_instrument_definition` and `add_order`; assert the recorded top has bid price `10'000` and quantity `200`.
2. **Duplicate packet:** send the same add packet twice; assert `Status::DuplicatePacket`, one live order, and unchanged top quantity.
3. **Partial cancel or execution:** add `200`, cancel `50` with `PacketBuilder::add_cancel` or execute `50` with `add_execute`; assert `OrderBook::order_quantity` is `150` and the top aggregate is `150`.
4. **Malformed or unknown input:** truncate a builder-produced packet or send an add before its definition; assert no book is created or changed and no publication occurs.

### Declare and skip

Say: “I have a correct incremental slice with duplicate suppression. I am explicitly not claiming gap recovery, multi-instrument order ownership, replace semantics, full depth, a pool, sockets, or threads in 45 minutes.” Also skip `AddOrderWithParticipant`, `ExecuteOrderWithPrice`, `Trade`, `SystemStatus`, `SnapshotComplete`, `StreamFramer`, `SpscRing`, and `FanoutPublisher`. Do not silently ignore them: unknown message types are skipped by declared length and counted later in the 90-minute metrics block. State that the real repository’s full target is `FeedHandler`, while this round deliverable is its proven core.

## 3. 60-minute scope — sequence safety and bounded order storage

### Target and time boxes

Keep the 45-minute vertical slice, then add the first production-grade policy: an unreconciled gap halts incremental mutation. Add one performance improvement: fixed-capacity order nodes.

| Minutes | Build now |
|---:|---|
| 0–35 | Finish the 45-minute slice, but reserve time: do not add replace or depth yet. |
| 35–43 | Use `SequenceTracker::observe` properly: advance by packet `message_count`, not by one. |
| 43–49 | Add `sequence::RecoveryController` state gating: gap means stale and no further incremental book changes. |
| 49–55 | Use `book::NodePool<OrderNode>` inside `OrderBook`; return `Status::PoolExhausted`, never grow. |
| 55–58 | Add three focused tests. |
| 58–60 | Compile, demonstrate the halt, and state the recovery boundary. |

### Minimal API and invariants

Use the existing sequence types instead of ad hoc booleans. The critical API is already small:

```cpp
mdfeed::sequence::SequenceObservation observation{};
const mdfeed::Status sequence_status = tracker.observe(
    channel, packet.header.sequence, packet.header.message_count, observation);
if (sequence_status != mdfeed::Status::Ok) {
    return sequence_status;
}
if (observation.outcome == mdfeed::sequence::SequenceOutcome::Gap) {
    recovery.on_gap(observation.expected, observation.received, observation.missing);
    return mdfeed::Status::SequenceGap;
}
if (!recovery.should_apply_incremental()) {
    recovery.on_incremental_suppressed();
    return mdfeed::Status::NotSynchronised;
}
```

On `FirstPacket`, call `RecoveryController::on_first_packet`. On `Gap`, call `on_gap(expected, received, missing)`, publish stale state if you have a publisher, and return `Status::SequenceGap`. Do **not** advance expected sequence across the hole; `SequenceTracker` intentionally leaves it unchanged. On every following live packet while `FeedState` is `GapDetected`, `Recovering`, or `Failed`, return `Status::NotSynchronised` and increment suppression. This is the halt-on-gap rule: an L3 book after a missing delta is fiction, even if its best prices look plausible.

Use the real pool API, not `new` per add:

```cpp
mdfeed::book::NodePool<mdfeed::book::OrderNode> pool(4);
mdfeed::NodeIndex index = mdfeed::kNullNode;
if (!pool.allocate(index)) {
    return mdfeed::Status::PoolExhausted;
}
mdfeed::book::OrderNode& node = pool[index];
node.id = 1001;
node.side = mdfeed::Side::Buy;
node.price = 10'000;
node.quantity = 200;
```

A real `OrderBook` uses indices in its intrusive FIFO list and `NodePool<OrderNode>` so order storage is allocated once at construction. Explain the choice without overselling it: pool allocation is bounded and cache-friendlier than per-order allocation; it is single-writer and fixed capacity. It does not solve price-level allocation in the reference `std::map`, and capacity must be sized from observed `pool_high_water()`.

Add these invariants to the 45-minute set.

* A packet covers `[sequence, sequence + message_count - 1]`; next expected is `sequence + message_count`. A zero-message heartbeat consumes no sequence space.
* `Duplicate` never moves expectation or mutates the book. `Gap` never mutates the book and makes `RecoveryController::should_apply_incremental()` false.
* Every allocated pool index is either live or on the free list. A full pool reports failure and preserves existing state.
* A removed order is unlinked from its price-level FIFO, erased from the order index, and its `NodeIndex` returned to the pool. Empty levels vanish.

### Three additional tests

1. **Multi-message arithmetic:** observe a packet at sequence `100` with count `4`, then one at `104`; assert `InOrder`. This mirrors `multi_message_packet_advances_by_message_count` in `test_sequence_tracker.cpp`.
2. **Gap halts:** apply a definition and add, omit a sequence, then deliver a later add. Assert `Status::SequenceGap`, `FeedState::GapDetected`, and that the later order does not exist. Deliver another packet and assert `Status::NotSynchronised`.
3. **Pool exhaustion and reuse:** create `OrderBook(kInstrument, 1)`, add one order, assert the second returns `Status::PoolExhausted`, delete the first, then assert the next add succeeds.

### Declare and skip

Say: “The book now fails closed on sequence loss; that is deliberate. I have not pretended that a gap can be repaired by continuing.” Defer recovery source I/O, snapshot stitching, out-of-order buffering, A/B feed arbitration, price-ladder optimisation, multi-instrument order-owner indexing, and depth. The repository’s `src/sequence/recovery_controller.cpp` models the next state machine; `src/pipeline/feed_handler.cpp` shows the exact suppression gate. Do not build a TCP client in this round.

## 4. 90-minute scope — recover, publish depth, verify, measure

### Target and time boxes

The 90-minute answer is the repository’s full deterministic correctness story: gap detection, snapshot-plus-replay recovery, L3-to-L2 depth, an independent invariant oracle, and counters. It is still single-threaded and socket-free.

| Minutes | Build now |
|---:|---|
| 0–50 | Complete the 60-minute scope, including halt-on-gap and the node pool; add the real `ReplaceOrder`/`OrderBook::replace_order` branch before recovery work. |
| 50–63 | Add `RecoverySource`, snapshot clear/rebuild, stitch point, replay, and resynchronisation. |
| 63–71 | Publish bounded `DepthSnapshot` on top-of-book change and expose `query_depth`. |
| 71–78 | Call `check_invariants` from tests after mutation sequences and after recovery. |
| 78–84 | Add the `metrics::FeedMetrics` block and packet-accounting identity. |
| 84–90 | Run end-to-end test, inspect stale/recovered publication, state production evolution. |

### Minimal API and recovery rules

Use the actual recovery seam. `sequence::FakeRecoverySource` returns complete MDF/1 packets; it is intentionally sufficient for the interview. A production TCP client belongs behind this seam and would need `transport::StreamFramer`, as the optional `adapters/linux/tcp_recovery_client.cpp` suggests.

```cpp
mdfeed::ManualClock clock{};
mdfeed::sequence::SequenceTracker tracker{};
mdfeed::sequence::RecoveryController recovery(clock);
mdfeed::sequence::FakeRecoverySource source{};
recovery.on_gap(100, 102, 2);

const mdfeed::Status begin = recovery.begin_recovery(source, 1);
if (begin != mdfeed::Status::Ok) {
    return begin;
}

// Snapshot messages rebuild authoritative state; SnapshotComplete supplies the stitch point.
const mdfeed::SeqNum snapshot_last_sequence = 101;
recovery.on_snapshot_complete(snapshot_last_sequence);
const mdfeed::Status sync = tracker.resynchronise(1, snapshot_last_sequence + 1);
if (sync != mdfeed::Status::Ok) {
    return sync;
}
recovery.on_recovery_complete();
```

In the full `FeedHandler::perform_recovery`, request from `RecoveryController::gap_from()`. Clear all local books before applying snapshot adds; otherwise stale orders survive and corrupt the authoritative snapshot. Process snapshot packets outside incremental sequence tracking. When `SnapshotComplete` arrives, use its declared sequence as the stitch point, call `SequenceTracker::resynchronise(channel, stitch + 1)`, then apply replay packets through normal sequence validation. Packets at or below the stitch point are duplicates relative to the snapshot and must not be applied twice. Call `on_recovery_complete` only after snapshot and replay complete. A failed request or timeout leaves the book halted; retries are bounded by `RecoveryPolicy::max_attempts`.

Before that recovery work, support `MessageType::ReplaceOrder` by calling `OrderBook::replace_order(msg.order_id, msg.new_order_id, msg.price, msg.quantity, result)`. Update the real pipeline’s `order_owner_` index when the order ID changes; execute, cancel, and delete identify an order but do not carry an instrument. Preserve the repository assumption that replacement is delete-then-add at the level, so it loses FIFO priority. Do not invent priority-preserving amend rules without a venue specification.

For L3-to-L2 publication, use the existing fixed-size value. `OrderBook::depth(levels, out)` aggregates price levels into `publish::DepthSnapshot`, capped by `publish::kMaxDepthLevels`. Populate `sequence`, `exchange_timestamp`, and `stale` in the pipeline. Publish the depth only when top-of-book differs, controlled by `FeedHandlerConfig::publish_depth_on_change`; this avoids sending hundreds of bytes for a deep-book event that does not move the top. Keep `BookUpdate` optional through `publish_book_updates`.

```cpp
mdfeed::publish::DepthSnapshot depth{};
book.depth(5, depth);
depth.sequence = sequence;
depth.exchange_timestamp = message.exchange_timestamp;
depth.stale = !handler.book_trusted();
publisher.on_depth(depth);

const mdfeed::book::InvariantReport report =
    mdfeed::book::check_invariants(book);
if (!report.structurally_sound()) {
    return mdfeed::Status::RecoveryFailed;
}
```

Do not run `check_invariants` per message in the hot path. It is O(orders + levels) and is a test oracle, debug assertion, or post-recovery audit. `structurally_sound()` intentionally permits `InvariantFlag::CrossedBook`; crossing is a data-quality signal, while broken links, aggregate mismatches, and pool-accounting mistakes are structural errors.

Add a plain `metrics::FeedMetrics` owned by the handler. Increment `packets_received`, one of `packets_applied`, `duplicate_packets`, `gap_events`, `malformed_packets`, or `suppressed_packets`, and message/book/recovery/publication counters at their actual branch. Preserve the repository identity:

```cpp
const std::uint64_t accounted = metrics.packets_applied +
    metrics.duplicate_packets + metrics.gap_events +
    metrics.malformed_packets + metrics.suppressed_packets;
const bool packet_accounting_holds = accounted == metrics.packets_received;
```

This is not observability theatre: a mismatched identity exposes an unclassified path. Keep counters as plain feed-thread fields. Export or atomically snapshot them later; do not put atomics or string-keyed metrics in this handler.

### Four additional tests

1. **Snapshot recovery and resume:** recreate `snapshot_recovery_rebuilds_the_book_and_resumes_incrementals` from `test_end_to_end.cpp`. Deliver a gap, queue snapshot packets plus `SnapshotComplete` and replay in `FakeRecoverySource`, call `perform_recovery`, then assert `FeedState::Synchronised`, the replayed delete took effect, and a subsequent incremental replace applies.
2. **Depth:** add two bids at one price and a worse bid plus two asks. Call `OrderBook::depth(2, depth)` and assert aggregate quantity, `order_count`, bid descending order, ask ascending order, and the `kMaxDepthLevels` cap.
3. **Invariant oracle:** after a lifecycle of add, partial execute, cancel, replace, and delete, assert `check_invariants(book).ok()` or, if crossed input was deliberately used, `structurally_sound()`.
4. **Metrics identity:** exercise valid, duplicate, malformed, gap, and suppressed packets; assert the accounting identity and non-zero `recoveries_started`/`recoveries_succeeded` after a successful recovery.

### Declare and skip

Say: “I have a deterministic snapshot-plus-replay model, not a venue-specific recovery implementation. The recovery source is fake by design; a real reliable stream needs framing because one read is not one message.” Defer `StreamFramer` integration, socket reconnect/backoff, recovery threading, reorder buffers, redundant-feed merge policy, per-instrument sharding, hardware timestamps, and metric export. Point to `test_stream_framer.cpp`, `test_recovery.cpp`, and `apps/demo_replay.cpp` for the already-separated follow-on work.

## 5. Scope comparison and omission language

| Budget | In | Deliberately out | Say this aloud |
|---|---|---|---|
| 45 min | Bounded packet/message decoding; instrument definition; add/cancel/delete/execute; integer TOB; duplicate suppression; four deterministic tests | Gaps, recovery, pool, depth, replace, sockets, threads | “I chose an end-to-end correct slice. Unsupported message types are safely skipped; state-changing omissions are explicit, not accidental.” |
| 60 min | Everything at 45 plus packet-range sequence arithmetic, halt-on-gap, stale/suppressed state, `NodePool<OrderNode>` | Snapshot/replay, full multi-instrument plumbing, depth, stream framing, A/B merge | “After a gap I stop rather than publish a plausible but invalid book. The fixed pool bounds allocation and failure.” |
| 90 min | Everything at 60 plus `ReplaceOrder`, `FakeRecoverySource`, snapshot stitch/replay, `DepthSnapshot`, `check_invariants`, `FeedMetrics` | Real TCP/UDP operations, threading, kernel bypass, reorder buffer, latency tuning beyond the pool | “The boundary is testable and correct. Production transport and concurrency attach at existing seams; they do not change book correctness.” |

## 6. Whiteboard before typing

Draw this boundary diagram and label ownership with arrows:

```text
DatagramSource (borrowed bytes)
  -> decode_packet / validate_payload
  -> SequenceTracker -> RecoveryController gate
  -> MessageCursor -> InstrumentMap
  -> OrderBook (one writer, L3 state)
  -> TopOfBook / DepthSnapshot (owning values)
  -> MarketDataPublisher

RecoverySource -> snapshot + replay -> resynchronise -> incremental resume
```

Then write only these eight real API lines, with the namespace shown in comments and no `using namespace`:

```cpp
// mdfeed::pipeline::FeedHandler
[[nodiscard]] mdfeed::Status on_datagram(std::span<const std::byte>,
    const mdfeed::transport::DatagramMetadata&) noexcept;
[[nodiscard]] mdfeed::Status perform_recovery() noexcept;
// mdfeed::protocol
[[nodiscard]] mdfeed::Status decode_packet(std::span<const std::byte>,
    mdfeed::protocol::PacketView&) noexcept;
[[nodiscard]] mdfeed::Status validate_payload(std::span<const std::byte>,
    std::uint16_t) noexcept;
// mdfeed::sequence::SequenceTracker
[[nodiscard]] mdfeed::Status observe(mdfeed::ChannelId, mdfeed::SeqNum,
    std::uint16_t, mdfeed::sequence::SequenceObservation&) noexcept;
// mdfeed::book::OrderBook
[[nodiscard]] mdfeed::Status add_order(mdfeed::OrderId, mdfeed::Side,
    mdfeed::Price, mdfeed::Quantity, mdfeed::book::MutationResult&) noexcept;
void depth(std::size_t, mdfeed::publish::DepthSnapshot&) const noexcept;
[[nodiscard]] mdfeed::book::InvariantReport check_invariants(
    const mdfeed::book::OrderBook&) noexcept;
```

Say packet bytes are borrowed only for the call; published data owns its contents. Say prices are integer ticks. Say the pipeline is single writer. These three facts prevent most design drift.

## 7. Checkpoint sentences to say out loud

* **At minute 0:** “I will implement an inbound feed handler, not a matcher. Executions are exchange facts that reduce a resting order; I will not generate trades.”
* **Before decoder code:** “The wire format is MDF/1 from this exercise, inspired by ITCH but not NASDAQ ITCH. I will bounds-check and decode fields explicitly, with status returns rather than exceptions.”
* **Before mutating a book:** “I validate the packet framing first so a bad count cannot leave a half-applied packet.”
* **At sequencing:** “Sequence is per packet range, so expected advances by message count. Duplicate means no mutation; a gap makes the local book untrusted.”
* **At the 45-minute cutoff:** “The intentional stub is recovery. I prefer a halted, observable stale book to an incorrect live-looking one.”
* **At the pool:** “This pool is the performance optimisation I can defend: allocation is bounded; exhaustion returns a status. I have not claimed that it eliminates every allocation.”
* **At recovery:** “A snapshot declares the sequence it already contains. I clear stale state, stitch at that sequence, replay after it, and only then resume.”
* **At publication:** “I publish owning values, never references into a mutable order book. A slow consumer must be moved behind a queue, not allowed to block this thread.”
* **At finish:** “The hot path remains bounded and single writer. I would profile before replacing maps, virtual boundaries, or adding kernel-bypass machinery.”

## 8. Anti-scope: do not build these in the round

Do not build a generic Disruptor, an MPMC framework, or a bespoke scheduler. `publish::SpscRing` exists only for a genuine one-producer/one-consumer handoff; the default is direct `MarketDataPublisher` calls. Do not build a full protocol dictionary: implement the message types needed for the promised slice, length-skip unknown types, and name the remaining ones.

Do not invent a threading model. `FeedHandler` and `OrderBook` are deliberately single-writer; threads add ownership, memory-ordering, and failure semantics before they solve a stated requirement. Do not integrate kernel bypass, busy polling, `recvmmsg`, NIC timestamps, CPU pinning, or NUMA placement. These are plausible production evolutions for `udp_multicast_receiver.cpp`, not evidence that the book is correct.

Avoid templates for their own sake. Existing `NodePool<T>` and `SpscRing<T, Capacity>` have a concrete storage reason; templating the whole pipeline in a live round harms readability. Do not write a logging framework, exception hierarchy, allocator abstraction, `std::variant` event bus, or configuration parser. `Status` plus a few counters is sufficient. Do not use floating-point prices, `reinterpret_cast` packet overlays, `new`/`delete` per order, `shared_ptr` on the hot path, `std::string` construction in the decoder, or `using namespace` in a header or excerpt.

## 9. Recovery plan when time or compilation fails

If time is short, stop expanding functionality and secure the proof. First make a direct `OrderBook` test compile; then make one `PacketBuilder` packet reach a `RecordingPublisher`; then add duplicate suppression. A tested 45-minute slice is better than a half-written recovery state machine.

If the full pipeline does not compile, test the seams independently: `test_order_book`-style direct calls, `test_sequence_tracker`-style `observe` calls, and `test_decoder`-style packet validation. Keep interfaces declared even if the wiring is unfinished, return `Status::NotSynchronised` or `Status::RecoveryUnavailable` from an explicit stub, and state exactly which path is not connected. Never fake success, swallow a status, or comment out a failing invariant.

If recovery is incomplete, preserve the 60-minute halt rule: return `Status::SequenceGap`, mark publication stale if available, and suppress later packets. If depth is incomplete, publish only `TopOfBook`; do not emit a partial `DepthSnapshot` while claiming it is full depth. If the pool is incomplete, say that the correctness version uses standard storage and identify `NodePool<OrderNode>` as the next isolated replacement. If a test helper fails, build the smallest packet with `PacketBuilder`, call the real public method, and assert one observable field.

## 10. Last five minutes checklist

- [ ] Restate: inbound reconstruction only; no matching, OMS, strategy, risk, or outbound gateway.
- [ ] Check every wire read is bounded; no `reinterpret_cast`; `Price` is an integer tick type.
- [ ] Check `Status` is handled at each decode, sequence, book, and recovery boundary.
- [ ] Check malformed packets are rejected before book mutation and unknown instruments do not create books.
- [ ] Check duplicate packets mutate nothing; a gap halts incrementals in the 60/90-minute scopes.
- [ ] Check add/cancel/execute/delete preserve aggregate quantity and remove empty levels.
- [ ] Check `TopOfBook` and `DepthSnapshot` own data and carry sequence/stale state.
- [ ] Check the 90-minute recovery stitch calls `resynchronise(stitch + 1)` before resumed incrementals.
- [ ] Check `check_invariants` is used in tests, not every hot-path mutation.
- [ ] Check the metrics accounting identity and explain every intentional omission in one sentence.
- [ ] Run the narrowest relevant target from `CMakeLists.txt` or, at minimum, show the four deterministic tests you would run.

The reference implementation is intentionally larger than any one live-coding deliverable. Read `apps/demo_replay.cpp` after practising: it demonstrates the 90-minute story—clean updates, duplicate drop, gap halt, snapshot/replay, resumed incrementals, depth, and metric accounting—without confusing the exercise with sockets or threads.
