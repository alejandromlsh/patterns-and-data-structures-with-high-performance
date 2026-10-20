# Low-Latency Market-Data Feed Design Guide

## A study guide for a two-hour C++ connectivity interview

This guide discusses the inbound market-data system in this repository. It is intentionally tied to the code: type names, status values, state transitions, and optimization claims refer to what exists here, not to a generic exchange-feed architecture. The wire format is the project's original, ITCH-inspired `MDF/1` format. It is **not** the NASDAQ ITCH specification, and this guide neither claims otherwise nor reproduces any proprietary or copyrighted exchange protocol text.

## 1. Purpose, audience, and how to use this guide

The target reader is an experienced C++ engineer preparing for a design-and-implementation interview for a low-latency connectivity role. The expected interview is not an invitation to recite a catalogue of fashionable techniques. It is a test of whether the candidate can establish correct boundaries, make loss and ordering explicit, preserve ownership, choose a simple first implementation, and articulate which measurements would justify a more aggressive design.

Use the guide in three passes. First, draw the data path from an exchange datagram to a published top-of-book update, naming the component responsible for each transition. Second, rehearse failure paths before happy paths: truncated packet, duplicate packet, sequence gap, unknown order, exhausted pool, recovery failure, and a consumer that cannot keep up. Third, implement the narrowest vertical slice under a clock. In a 60-minute coding round, correctness of a bounded parser and a small order book is more persuasive than an unfinished generic lock-free framework.

The repository's core boundary is deliberately narrow. `FeedHandler` accepts an `mdfeed::DatagramSource`, validates a packet through `protocol::decode_packet` and `protocol::validate_payload`, observes sequence with `SequenceTracker`, decodes `FeedMessage` values, maps instruments with `InstrumentMap`, mutates an `OrderBook`, and notifies a `MarketDataPublisher`. The Linux adapters are optional: the portable core can be tested with fakes without opening a socket. That separation is a useful interview answer: transport integration and feed correctness have different failure modes and should not be inseparable.

A good verbal opening is: “I will build a single-writer inbound reconstruction pipeline first. It validates framing before mutation, treats an unreconciled gap as a trust failure, rebuilds from recovery, and publishes owned snapshots. I will only introduce batching, cores, kernel bypass, or asynchronous fan-out after I can state the measured bottleneck and the changed ownership contract.” That statement establishes an order of reasoning rather than prematurely promising nanoseconds.

This document is PDF-export friendly: headings are stable, tables collect contracts, and code excerpts are intentionally small. Read code excerpts as design anchors, not as material to memorize character by character. In an interview, state the invariant and failure mode that makes an excerpt necessary.

## 2. Scope and explicit non-goals

The implemented scope is the inbound path:

```text
exchange transport
  -> datagram or recovery bytes
  -> packet/framing validation
  -> sequence validation
  -> MDF/1 message decoding
  -> normalized FeedMessage values
  -> instrument mapping
  -> L3 local book reconstruction
  -> top-of-book, depth, and book-update publication
```

The system reconstructs **local state from exchange-published events**. It is not an order-entry system and it does not originate trading decisions. An `AddOrder` message creates a local representation of a resting order reported by the venue. `CancelOrder`, `DeleteOrder`, `ReplaceOrder`, and execution messages modify that representation because the exchange reported that effect. The local process never chooses which two orders trade, never applies a matching rule to discover an execution, and never allocates priority between participants.

| In scope | Explicitly not in scope | Why the distinction matters |
| --- | --- | --- |
| UDP multicast ingestion and packet metadata | A production exchange-network deployment | The adapter expresses the socket contract; deployment tuning is an evolution. |
| TCP-style byte-stream framing primitives | A complete recovery-session protocol | `StreamFramer` proves bounded framing, not authentication or venue workflow. |
| Original MDF/1 decoding | A claim of compatibility with NASDAQ ITCH | The format is project-owned and merely ITCH-inspired. |
| Instrument definition and state mapping | Security master, symbology service, entitlement system | `InstrumentMap` is a bounded local lookup table. |
| L3 reconstruction plus aggregate price levels | Exchange matching engine, OMS, risk, strategy, order gateway | The feed consumes exchange facts; it does not make market decisions. |
| Direct publication and an optional SPSC building block | A universal event bus or generic MPMC platform | The default is a bounded, inspectable ownership path. |

The matching-engine boundary is worth defending carefully. An exchange matching engine owns the authoritative incoming order flow, applies venue priority and eligibility rules, determines fills, and emits market-data updates. This feed is downstream of that decision. Its L3 book stores individual resting orders and also maintains aggregated quantity and order count per price level because consumers want both identity-aware reconstruction and level-based views. Those aggregates are derived local state, not a matching algorithm. A crossed local book is therefore a data-quality or synchronization signal, not a cue to “match” the best bid and ask. Doing so would conceal the feed problem and fabricate executions.

The code reinforces that distinction. `OrderBook::execute_order` takes an `OrderId` and an exchange-reported quantity. It reduces or removes that one order. There is no API accepting an aggressor and selecting a passive counterpart. `Trade` is observed and published as a trade; it does not search the book. `ReplaceOrder` changes a reported order identity and attributes; it does not infer a replacement from prices. Say this explicitly when an interviewer calls the component an “order book”: this is an **L3 market-data reconstruction book**, not an exchange matching engine.

Other deliberate non-goals include persistence, a historical database, strategy-specific conflation policy, cross-venue normalization, real-time risk, durability across process restart, and every possible transport acceleration. These are valid production concerns, but adding them before defining gap behavior creates a large system with no trusted state.

## 3. Questions to Clarify Before Designing

Do not choose a data structure before asking what the venue means. A senior design answer turns ambiguity into a short, organized question list and then states provisional assumptions. The questions below are intentionally extensive; in an interview, prioritize the first five minutes and revisit relevant groups during the design.

### Venue and message semantics

1. Is the venue feed authoritative for the instrument, or is it only one of several views?
2. Does an add always precede every cancel, delete, execution, and replace for an order ID within a recovery epoch?
3. Are order IDs unique globally, unique per instrument, unique per channel, or reusable after deletion?
4. Does `ReplaceOrder` retain time priority, lose priority and join the tail, or have venue-specific cases based on changed price or size?
5. Can a replace change side or instrument? The implementation assumes it cannot change side and receives an old and new ID.
6. Does `ExecuteOrder` carry only executed quantity, while `ExecuteOrderWithPrice` carries the execution price? Are executions guaranteed consistent with displayed resting quantity?
7. Is `Trade` informational, book-affecting, or both? In this code it is not a book mutation.
8. Can cancels or executions be delivered after an instrument halt, and should a halt preserve the last displayed book?
9. What do `PreOpen`, `Open`, `Halted`, and `Closed` mean to a consumer? Can orders remain visible through a halt?
10. Which message types may be added in a future protocol version, and should unknown declared-length messages be skipped or treated as fatal?
11. Is a declared price scale immutable for an instrument session? What happens after a corporate action or symbol mapping change?
12. Are zero price, zero quantity, negative price ticks, odd-lot quantities, or off-book trades valid in any message class?

### Snapshot and recovery mechanics

1. Is recovery requested by sequence range, retransmission request, snapshot channel, TCP endpoint, or another mechanism?
2. Is the recovery stream composed of full MDF/1 packets, raw framed messages, or a distinct snapshot format?
3. What identifies the snapshot boundary: `SnapshotComplete`, a sequence number, an end-of-image packet, or session metadata?
4. Does a snapshot include instrument definitions before orders, and are definitions repeated on every recovery?
5. Are increments buffered while the snapshot is applied, or can the recovery source provide snapshot plus a continuous replay ending at the live sequence?
6. What exact sequence is represented by `FeedMessage::snapshot_last_sequence`? Is the next permitted incremental packet exactly that value plus one?
7. Can another gap occur during replay? The safe answer is to fail the attempt rather than pretend the snapshot made the replay complete.
8. How many attempts, how long per attempt, and when does the operation alert or fail over to another feed?
9. Is there a session reset that invalidates all order IDs and sequence assumptions even when numerical sequence values appear contiguous?
10. Can a consumer receive a stale-but-labeled book while recovery is underway, or must it receive no book at all?

### Redundant A/B feeds and sequencing

1. Are A and B byte-for-byte redundant, or can each leg have distinct packetization, timestamps, channels, or loss patterns?
2. Do both legs use the same logical `ChannelId` and sequence domain? If yes, arbitration must happen before or through one `SequenceTracker`.
3. Is the first-arriving packet always preferred, or are timestamps and sequence completeness used to choose a leg?
4. Can packets be duplicated within a leg as well as across legs?
5. Is a packet sequence number the first message sequence with a message count, as in this code, or a packet ordinal only?
6. Are zero-message heartbeats allowed, and do they consume sequence numbers?
7. What is the maximum out-of-order window? The current tracker treats any packet starting below expected as duplicate rather than retaining a reorder window.

### Capacity, rate, and latency

1. How many instruments can be live? `InstrumentMap` defaults to a bounded capacity of 64, which is a policy, not a universal market assumption.
2. What is the maximum simultaneous L3 order count per instrument? `OrderBook` defaults to 4096 pool nodes.
3. What are median, p99, and burst message rates per channel and across channels?
4. What is the largest valid UDP datagram? The protocol limits it to `kMaxDatagramSize == 2048`.
5. How many messages can occur in one packet, and how much work can a worst-case packet cause?
6. What latency budget matters: wire-to-decode, wire-to-publish, consumer-observed freshness, or recovery completion?
7. Which percentile is contractual: p99, p99.9, p99.99, maximum during market open, or a loss-rate threshold?
8. Is predictable tail latency more valuable than peak throughput? This affects batching and whether a feed thread busy-polls.
9. How much memory is available for per-instrument pools, buffered increments, snapshots, and consumer queues?

### Consumer topology and publication semantics

1. Who consumes the output: one strategy thread, multiple strategies, a recorder, risk, analytics, or a UI?
2. Does each consumer need every L3 mutation, or only latest top-of-book/depth state?
3. Can consumers block, allocate, log, or perform I/O in their callback? The default direct-dispatch contract says no.
4. Must slow consumers receive every update, be disconnected, receive conflated state, or apply their own backpressure?
5. Is per-instrument ordering sufficient, or must cross-instrument order be preserved?
6. May a consumer retain a published object after the callback returns? It may if the object owns its values; it may not retain a mutable book reference.
7. Is a `BookUpdate` needed for every accepted message, or is top-of-book/depth-only publication enough?

### Ownership, threading, and runtime environment

1. Is one feed handler assigned per logical channel, per NIC queue, per instrument shard, or per process?
2. Who owns a book and its `NodePool` at every point? The simple answer is one feed thread is the sole mutator.
3. Is recovery performed synchronously on that thread, or does a recovery worker produce a bounded handoff to it?
4. Are callbacks allowed on the feed thread, and what protects it from accidental locking or blocking?
5. Which CPU cores, NUMA node, NIC queues, and IRQs will the process use?
6. Is the host permitted to use CPU isolation, busy polling, huge pages, `AF_XDP`, DPDK, or kernel-bypass drivers?
7. Is the process containerized, virtualized, or sharing cores with noisy workloads? A design that assumes dedicated hardware should say so.

These questions are not delay tactics. They determine whether “correct” means preserving venue semantics, whether the book can be trusted after a loss, and whether an optimization is relevant. State defaults if an interviewer withholds detail: single logical channel, one writer, contiguous packet sequence range, bounded image/replay recovery, and direct dispatch to a nonblocking consumer.

## 4. End-to-end architecture and module boundaries

The architecture uses small modules with contracts that can be tested independently. The desired flow is not merely a list of classes; it is a sequence of narrowing trust boundaries.

```text
DatagramSource / UdpMulticastReceiver
             |
             v
       FeedHandler::on_datagram
             |
             +-- protocol::decode_packet / validate_payload
             +-- SequenceTracker
             +-- RecoveryController
             +-- protocol::MessageCursor / decode_message
             +-- InstrumentMap
             +-- OrderBook + book::check_invariants in tests
             +-- MarketDataPublisher
```

| Module | Actual responsibility | What breaks if it is merged carelessly |
| --- | --- | --- |
| `transport::DatagramSource` | Supplies an owned-until-next-call datagram span and `DatagramMetadata`. | Socket lifetime, recv batching, and parser correctness become impossible to fake independently. |
| `protocol` decoder | Validates MDF/1 layout and produces value-style `PacketView` and `FeedMessage`. | A malformed packet can mutate a book before length/count failure is discovered. |
| `SequenceTracker` | Classifies packet ranges as first, in-order, duplicate, or gap. | Duplicate suppression and recovery policy become scattered across message handlers. |
| `RecoveryController` | Expresses feed trust state, attempts, timeout policy, and snapshot/replay stitch. | A sequence gap becomes a logged warning instead of a state transition that stops unsafe mutation. |
| `InstrumentMap` | Bounded ID-to-dense-index mapping and trading state. | Symbol definition policy leaks into order lookup and book storage. |
| `OrderBook` | Owns one instrument's L3 orders, levels, aggregates, and FIFO links. | A parser or publisher can acquire illicit access to mutable book internals. |
| `publish` | Delivers owned `TopOfBook`, `DepthSnapshot`, and `BookUpdate` values. | Consumer lifetime and latency behavior become an accidental property of the book. |
| `metrics::FeedMetrics` | Counts outcomes rather than inventing a second control plane. | Operators cannot distinguish wire loss, malformed input, gaps, and rejected book operations. |

`FeedHandler` is intentionally an orchestrator rather than a universal abstraction factory. It owns the current `SequenceTracker`, `RecoveryController`, `InstrumentMap`, vector of per-instrument books, order-owner lookup, last top-of-book state, and metrics. It borrows a publisher, clock, and optional recovery source. That ownership map makes single-threaded mutation legible.

The first important ordering is packet validation before packet application. `process_packet` calls `decode_packet`, then `validate_payload`, before processing any `MessageCursor` result. The prescan validates that declared message lengths tile the payload exactly and that message count agrees. If malformed framing is found, no message from that packet is applied. This is atomicity around packet framing, not a promise that all semantically valid messages in an accepted packet are reversible: an individual book operation can be rejected and counted while later decoded messages are still considered. Be exact about that distinction.

The second ordering is sequence trust before incremental mutation. On a first packet, `RecoveryController::on_first_packet` can establish live state under the assumed initial conditions. On an in-order packet, it may proceed. On a duplicate it returns `Status::DuplicatePacket`; on a gap it returns `Status::SequenceGap`, marks published state stale, and requires recovery before further incrementals can be trusted. A component boundary is successful when it makes the unsafe action hard to express.

Do not merge the `OrderBook` and publisher to avoid “copy cost.” A consumer must never receive a reference into mutable book internals, because the feed writer may unlink a node or reuse a pool slot on the next message. `TopOfBook`, `DepthSnapshot`, and `BookUpdate` carry values across the boundary. Copying a small fixed-depth snapshot is a consciously paid ownership cost; it is much cheaper than debugging a use-after-mutation race.

## 5. UDP multicast transport

UDP multicast is attractive for fan-out and latency, but it provides datagrams, not a reliable ordered stream. Datagram boundaries are preserved: one received datagram is one unit passed to the packet decoder. UDP does not promise delivery, ordering, uniqueness, or recovery after a receiver overflow. A receiver therefore must not turn `recv` success into “the book is correct.” Sequence tracking and recovery are core correctness mechanisms, not optional telemetry.

The Linux adapter is `linux::UdpMulticastReceiver`, implementing `transport::DatagramSource`. Its configuration includes group address, interface address, port, socket receive-buffer size, timestamp and overflow reporting toggles, and logical channel. Defaults include multicast group `239.1.1.1`, port `31337`, a 16 MiB `SO_RCVBUF`, and a fixed `kBatchSize` of 32 datagrams with `kDatagramCapacity` equal to the 2048-byte protocol maximum. It opens an IPv4 datagram socket, sets `SO_REUSEADDR`, requests `SO_RCVBUF`, optionally enables `SO_RXQ_OVFL` and `SO_TIMESTAMPNS`, binds `INADDR_ANY` at the port, joins with `IP_ADD_MEMBERSHIP`, and sets nonblocking mode.

The receiver uses `recvmmsg` with `MSG_DONTWAIT`, preallocating the buffer and ancillary-control structures. `recvmmsg` is the batched Linux form of the same `msghdr`/control-message mechanism commonly used with `recvmsg`; the current adapter calls the former, not a standalone `recvmsg` loop. Ancillary messages are examined for software receive timestamps and kernel receive-queue overflow counts. A datagram marked `MSG_TRUNC` is discarded and counted as truncated rather than passed to a parser that expects a complete packet. `DatagramMetadata` records receive timestamp, logical channel, and whether a timestamp is hardware-derived; in this adapter the timestamp is software-derived, so `hardware_timestamp` is false.

`SO_RXQ_OVFL` reports a cumulative kernel queue overflow counter. The adapter retains the highest observed value as `transport_drops()`. That is a useful loss signal, but it is not a substitute for protocol sequence gaps: the feed handler does not automatically fold `transport_drops()` into `FeedMetrics`, and queue accounting cannot identify every loss location. Monitor both.

### A/B arbitration

Redundant A/B multicast legs reduce the chance that one loss becomes a gap, but they introduce a common conceptual error: running an independent sequence tracker per socket and then merging books. If both legs represent the same logical `ChannelId` and sequence domain, use one arbitration point or one `SequenceTracker` for that logical channel. The first packet in sequence is applied; the later copy is classified duplicate. Two independently mutating books make it easy to apply the same exchange event twice or to publish inconsistent freshness.

A simple first policy is “first arrival wins, duplicate drops.” It is defensible if packet bytes and sequence semantics are redundant and the handler remains single-writer. More sophisticated policies require clarified assumptions: leg-specific timestamps, different packetization, bounded reordering, or a micro-wait for a missing A packet before accepting B. Do not add a reorder heap merely because redundancy exists; it adds latency and state that must itself recover correctly.

### Linux details and operational consequences

| Mechanism | Role in the adapter or deployment | Failure mode it addresses |
| --- | --- | --- |
| `socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP)` | Opens UDP reception. | Establishes datagram rather than stream semantics. |
| `bind` plus `IP_ADD_MEMBERSHIP` | Receives a group on a port/interface. | Without membership, packets never reach the socket. |
| `SO_RCVBUF` | Enlarges the kernel socket queue. | Reduces, but cannot eliminate, user-space scheduling loss. |
| `recvmmsg` | Receives up to 32 prepared datagrams per syscall. | Lowers syscall overhead during bursts. |
| `SO_TIMESTAMPNS` | Requests software receive timestamps. | Gives a kernel-adjacent timestamp, not NIC wire time. |
| `SO_RXQ_OVFL` | Exposes kernel receive-queue drops. | Makes overload visible instead of silently blaming the venue. |
| Nonblocking socket | `next` can return without stalling the feed loop. | Avoids accidental blocking in a latency-critical thread. |
| CPU affinity / IRQ policy | Deployment evolution, not adapter code. | Avoids migration, cache disruption, and IRQ contention. |

The performance frontier must be presented honestly. The repository does **not** implement NIC hardware timestamps, PTP discipline, `SO_TIMESTAMPING`, `SO_BUSY_POLL`, CPU pinning, CPU isolation, RSS steering, `AF_XDP`, DPDK, or kernel bypass. These are documented evolutions. Hardware timestamps would require NIC support and a timestamping configuration such as `SO_TIMESTAMPING`, and they must be correlated with a clock domain. Busy polling trades CPU for wake-up latency. Batching with `recvmmsg` trades syscall cost against waiting for a batch. RSS and NIC queue steering must match process and NUMA placement. `AF_XDP` and DPDK change the ownership and buffer-lifecycle model substantially; they are not a switch to flip after a `recv` loop.

A measured evolution sequence is more credible than an extreme design on day one: observe receive-queue overflows and p99 wire-to-handler time; pin the thread and align IRQ/RSS if scheduler noise dominates; tune batch size if syscall overhead dominates; evaluate a bypass path only when kernel work demonstrably limits the target. Even then preserve the same downstream contracts: complete bounded datagrams, one logical sequence domain, no mutation after an unreconciled gap, and owned publication values.

## 6. TCP recovery/replay

UDP is naturally packet-oriented; TCP is a byte stream. Treating a TCP `read` as “one message arrived” is a classic correctness failure. A read may return a prefix of a message, several messages, a message plus a prefix of the next one, zero because a nonblocking socket would block, or a negative result on closed/error according to the source abstraction. The recovery-side parser must therefore have explicit framing and bounded buffered state.

The portable primitive is `transport::StreamFramer`. It owns a vector allocated once at construction, with a minimum capacity of 1024 bytes. `fill` and `push_bytes` append as much as fits; `next` returns `FrameResult::Message`, `FrameResult::NeedMoreData`, or `FrameResult::Error`. It reads the same MDF/1 message header convention: length includes the four-byte message header. A declared length smaller than the header or larger than capacity is rejected. When enough bytes are present, it calls the normal decoder rather than creating a second interpretation of wire fields. Compacting consumed bytes uses bounded `memmove`, not an unbounded growth policy.

This boundedness is not cosmetic. An untrusted peer or a corrupted length field must not cause a recovery process to allocate until the host is exhausted. The maximum framing buffer is a deliberate capacity contract. If a venue really permits a larger message, increase the configured capacity after measuring and documenting the maximum; do not silently turn malformed input into allocation pressure.

```cpp
transport::StreamFramer framer{4096};
std::array<std::byte, 17> bytes{};
const std::ptrdiff_t n = source.read(bytes);
if (n > 0) {
    const Status status = framer.push_bytes(
        std::span<const std::byte>{bytes.data(), static_cast<std::size_t>(n)});
    if (status != Status::Ok) {
        // Abort this recovery attempt; framing is no longer trustworthy.
    }
}
```

The Linux implementation, `linux::TcpRecoveryClient`, implements `transport::ByteStreamSource`. It creates a `SOCK_STREAM` socket, configures `TCP_NODELAY` and receive buffer sizing, connects, then sets nonblocking mode. `send_all` handles partial sends, but its current `EAGAIN` behavior is a spin with a comment that production should use poll/epoll. Its `read` maps `EAGAIN` and `EINTR` to zero and EOF/error to negative. It exposes byte and short-read metrics. It does not implement the complete venue recovery protocol, reconnect orchestration, heartbeat scheduling, authenticated login, or production backpressure handling.

That limitation is an interview opportunity. Explain the surrounding session state machine you would add: connection establishment; login or request; request range/image; wait for data with an attempt deadline; parse framed messages; detect heartbeat silence; close/reconnect with bounded backoff; and report an exhausted retry budget to the feed trust state. Do not conflate a live TCP connection with a healthy snapshot. A connected peer that has stopped making progress is a recovery timeout.

TCP provides ordered reliable bytes within its connection, but it can impose head-of-line blocking: a missing segment blocks delivery of later bytes. That may be acceptable for recovery because correctness is more important than live path latency. It is not an argument to put the live multicast feed on TCP. Similarly, TCP sender backpressure protects memory only if the client does not spin indefinitely and only if the session owner has a policy for slow peer progress.

Fakes prove the subtle parts before live sockets obscure them. `FakeByteStreamSource` can return deliberately small chunks, including one byte at a time, and can close at a chosen point. Tests exercise partial headers, partial bodies, multiple messages in a chunk, would-block behavior, connection close, invalid lengths, and capacity bounds. These tests prove that framing does not accidentally depend on packet-like `read` behavior. They do not prove that a production venue endpoint reconnects correctly; that needs an integration harness and real session semantics.

The current `RecoverySource` used by `FeedHandler::perform_recovery` yields spans interpreted as MDF/1 packets. `StreamFramer` is therefore an independently tested byte-stream building block, not yet wired as a TCP-to-`RecoverySource` adapter in the pipeline. State that detail rather than claiming a complete TCP recovery path exists.

## 7. Binary protocol design

MDF/1 has an intentionally small binary envelope. Fixed-width integers have defined sizes; multi-byte integers are big-endian; prices are signed integer ticks; and messages declare their total length. The protocol header is 20 bytes and contains magic, version, channel, session, first covered packet sequence, message count, and payload length. The magic is `0x4D44`, the version is `1`, and packet size is bounded by `protocol::kMaxDatagramSize` (2048). Each message begins with a four-byte header containing total message length, type, and reserved flags.

| Message type | Wire tag | Total bytes | Role in local reconstruction |
| --- | ---: | ---: | --- |
| `InstrumentDefinition` | `D` | 32 | Defines symbol, price scale, lot size, and identity. |
| `AddOrder` | `A` | 40 | Adds a resting order. |
| `AddOrderWithParticipant` | `P` | 44 | Adds a resting order with participant data. |
| `ExecuteOrder` | `E` | 24 | Applies exchange-reported execution quantity. |
| `ExecuteOrderWithPrice` | `X` | 36 | Applies execution with reported price information. |
| `CancelOrder` | `C` | 24 | Reduces a reported resting order. |
| `DeleteOrder` | `F` | 20 | Removes a reported resting order. |
| `ReplaceOrder` | `R` | 40 | Replaces a reported order ID/attributes. |
| `Trade` | `T` | 32 | Reports a trade without searching or matching the local book. |
| `SystemStatus` | `S` | 17 | Updates an instrument trading state. |
| `SnapshotComplete` | `Z` | 28 | Provides the snapshot/replay stitching boundary. |

`FeedMessage` is a normalized, owning value representation: it carries type, side, trading state, flags, exchange timestamp, instrument ID, old/new order IDs, integer price, quantities, symbol and participant fixed arrays, price scale, lot size, and `snapshot_last_sequence`. It avoids a parser handing out views into an input buffer that will be reused by the next receive. The trade-off is a roughly fixed-size value that can be copied predictably; the hot path does not allocate one heap object per decoded message.

Prices use `Price`, an `int64_t` integer tick representation. `price_scale` from an instrument definition tells consumers how to display or interpret the integer, while the book compares exact integers. Floating-point prices are banned from book identity and aggregation because binary floating point cannot represent many decimal fractions exactly and because equality, ordering, and hash/level lookup become fragile. A book needs `10000` ticks to mean exactly the same value every time, not “approximately 100.00.” Quantities are `uint64_t`; order, instrument, and sequence aliases make intent clear at interfaces.

The decoder uses explicit helpers such as `byte_order::load_be16`, `load_be32`, `load_be64`, and `load_be_i64`. It checks bounds before loading. It does not reinterpret a potentially unaligned network byte buffer as a packed C++ struct with `reinterpret_cast`; that would couple correctness to alignment, aliasing, representation, and host endian assumptions. C++ object layout is not a network format.

```cpp
const std::uint16_t length = byte_order::load_be16(bytes, offset);
if (length < protocol::kMessageHeaderSize ||
    length > bytes.size() - offset) {
    return Status::BadMessageLength;
}
```

The exact code has its checks distributed through decoder functions, but this is the essential pattern: validate before subtracting/advancing; do arithmetic in a way that cannot overflow the remaining span; then decode fixed fields. A packet must have the right magic and version, fit the maximum datagram size, include a full header, and have a payload whose actual size equals declared `payload_length`. Known message types have exact expected lengths. Unknown type values are safely skippable only when their declared bounded length is structurally valid; the cursor can report `Status::UnknownMessageType` without losing framing alignment.

`Status` values make ordinary hostile-input and capacity outcomes explicit instead of using exceptions in the hot path. Exceptions would complicate the per-packet control flow and make it harder to account for a rejected packet. There are still ordinary C++ container allocations when a new instrument or new `std::map` price level is created, so do not claim the whole program is allocation-free under every circumstance. The intended property is no per-message heap allocation in decoding and fixed storage for the order nodes, not magical absence of all allocation.

| Status group | Actual `Status` values | Design response |
| --- | --- | --- |
| Packet framing | `TruncatedPacketHeader`, `BadMagic`, `UnsupportedVersion`, `PayloadLengthMismatch`, `PacketTooLarge` | Reject before application; count malformed packet. |
| Message framing | `TruncatedMessageHeader`, `TruncatedMessageBody`, `BadMessageLength`, `MessageCountMismatch`, `UnknownMessageType` | Prescan and cursor validation prevent boundary drift. |
| Sequence/channel | `DuplicatePacket`, `SequenceGap`, `ChannelOutOfRange` | Drop duplicate or stop incremental application and recover. |
| Instrument | `UnknownInstrument`, `DuplicateInstrument`, `InstrumentTableFull` | Reject/map explicitly; capacity is a policy. |
| Book | `DuplicateOrderId`, `UnknownOrderId`, `PoolExhausted`, `LevelNotFound`, `QuantityUnderflow`, `ZeroQuantity`, `InvalidPrice`, `BookCapacityExceeded` | Preserve book invariants and count the rejection. |
| Recovery | `NotSynchronised`, `RecoveryInProgress`, `RecoveryUnavailable`, `RecoveryFailed` | Make trust state observable, never silently continue. |
| Publication queue | `QueueFull` | Apply declared slow-consumer policy rather than block the writer. |

### Prescan and packet application atomicity

A seemingly harmless loop that decodes and applies one message at a time is unsafe if it discovers a truncated final message after mutating earlier ones. MDF/1 avoids that framing failure with `validate_payload(payload, message_count)`: it walks the message headers and lengths before book application, verifies that every declared message body is present, verifies exact payload tiling, and checks the declared count. `FeedHandler` calls it after packet header validation and before applying any cursor result.

That yields a useful atomicity boundary: invalid packet framing produces no partial local state. It does not mean every semantic condition inside an otherwise well-formed packet is transactional. For example, an unknown order in an execution can be counted as a book error and may escalate to recovery while subsequent decodable messages exist. Separately, each `OrderBook` mutation is designed around invariant I8: on a non-`Ok` mutation outcome, that operation leaves the book unchanged. Be accurate about both scopes; exaggerated “fully atomic packet transaction” claims invite probing questions.

Forward compatibility comes from declared lengths plus a versioned envelope. A newer sender can add a type that an older receiver skips if the length is safe, and the receiver can count `unknown_messages`. A semantic change to an existing tag still requires version/compatibility policy; length-delimited framing is not a license to pretend unknown price semantics are safe for trading.

## 8. Sequence tracking and the recovery state machine

A packet sequence in this design denotes a contiguous range: a packet starts at `sequence` and covers `message_count` sequence positions. After accepting it, the expected sequence becomes `sequence + message_count`. A zero-message heartbeat consumes no sequence positions. `SequenceTracker::observe(channel, sequence, message_count, SequenceObservation&)` records expected values per channel and classifies the input as `FirstPacket`, `InOrder`, `Duplicate`, or `Gap`.

The practical rule is simple: apply a range once, drop a repeated range, and never guess through a hole. A packet beginning below expected is duplicate, including a partially overlapping late packet under the current simple policy. A packet beginning above expected is a gap, and the tracker deliberately does not advance expected over it. The missing range remains visible for recovery rather than being erased by an optimistic counter update. `resynchronise` establishes the expected sequence after a known snapshot boundary.

An incremental L3 book must never silently continue after an unreconciled gap. Suppose an add was lost and later a cancel is seen. Applying the cancel may be rejected as `UnknownOrderId`; ignoring the error produces a book whose aggregates happen to look plausible but whose individual order state is wrong. Worse, a lost delete followed by a reused order ID can produce a duplicate. The correct behavior is to label the book untrusted, stop applying ordinary incrementals, and recover a consistent image plus replay. “We will probably get the next update” is not a reconciliation mechanism.

`RecoveryController` formalizes this with `FeedState` values:

| State | Meaning | Incremental application |
| --- | --- | --- |
| `Initialising` | No trusted live sequence has yet been established. | Depends on first-packet policy; normal startup can establish it. |
| `Synchronised` | Sequence and local reconstruction are trusted under stated assumptions. | Allowed. |
| `GapDetected` | A required sequence range is missing. | Forbidden. |
| `Recovering` | Snapshot/replay request is being attempted. | Forbidden except controlled recovery image/replay path. |
| `Failed` | Attempts or recovery protocol have failed. | Forbidden until external intervention/restart policy. |

`RecoveryPolicy` defaults to three attempts and a 50 ms attempt timeout. `RecoverySource` provides `request(channel, from_sequence)`, `next(span)`, and `close`; `FakeRecoverySource` supplies scripted data in tests. `begin_recovery`, `on_snapshot_complete`, `on_recovery_complete`, `on_recovery_fail`, and `attempt_timed_out` make transitions testable rather than hiding a retry loop in socket code.

Snapshot stitching is the trust-critical operation. Recovery clears local books and order ownership, applies snapshot content, sees `SnapshotComplete`, reads its `snapshot_last_sequence`, then calls `SequenceTracker::resynchronise(channel, last_sequence + 1)`. Replayed incremental packets must then be observed and applied contiguously until the recovery source has delivered a state that meets the live boundary. A gap during replay fails the attempt. Only then is `FeedState::Synchronised` restored. Consumers can interpret `FeedHandler::book_trusted()` as the compact answer to “may I use this local reconstruction as current?”

There is an important implementation nuance. `FeedHandler::perform_recovery` runs synchronously for deterministic behavior and uses the `RecoverySource` packet spans. `RecoveryController` exposes bounded attempts and timeout checks, and its tests cover the policy; the current pipeline loop does not itself call `attempt_timed_out` while consuming a source. A production integration must poll that controller deadline and arrange nonblocking recovery progress. Calling a controller API “implemented timeout recovery” when the transport loop never consults it would be inaccurate.

A/B redundancy can prevent entering this state when the second leg supplies the missing range, but it does not weaken the rule. Once neither leg supplies a contiguous sequence, the feed is untrusted. Publish an explicitly stale top-of-book if the consumer contract permits it, or suppress it; never silently label the old state current.

## 9. L3 order book

An L3 market-data book stores individual resting orders and aggregate state at every occupied price level. For one `InstrumentId`, `OrderBook` owns a fixed-capacity `NodePool<OrderNode>`, an `OrderIndex` from `OrderId` to node index, bid and ask level maps, and per-level FIFO links. `OrderNode` stores ID, price, quantity, side, and `next`/`prev` node indices. `PriceLevel` stores total quantity, order count, head, and tail. Bids use a descending `std::map<Price, PriceLevel, std::greater<Price>>`; asks use ascending order. Therefore the first bid map entry is best bid and the first ask entry is best ask.

The key word is reconstruction. The book applies an exchange-reported add, cancel, delete, replace, or execution effect. It maintains FIFO ordering within a local level because that order is part of the reconstructed resting-order state and useful for validation/consumer semantics. It does **not** determine matching. The matching engine is exchange-side and authoritative. Do not see two local best prices and decide to cross them; a local crossed state is a signal to inspect data quality, sequencing, or venue semantics.

| Operation | `OrderBook` API | Local effect | Matching-engine boundary |
| --- | --- | --- | --- |
| Add | `add_order(id, side, price, quantity, result)` | Allocate node, index ID, append to level tail, add aggregates. | Does not decide whether the order should execute. |
| Execute | `execute_order(id, quantity, result)` | Reduce reported order; unlink/remove when fully executed. | Quantity comes from exchange report; no counterpart is selected. |
| Cancel | `cancel_order(id, quantity, result)` | Reduce reported order; unlink/remove if exhausted. | Applies venue-reported cancel only. |
| Delete | `delete_order(id, result)` | Remove complete resting order. | Does not infer a deletion from time or price. |
| Replace | `replace_order(old_id, new_id, price, quantity, result)` | Validates then substitutes reported identity/attributes, joining tail under current semantics. | Does not derive priority retention; venue semantics must be clarified. |
| Trade | feed-level handling | Counts/possibly publishes reported trade. | Does not mutate by searching for orders to match. |

The node pool is a real current optimization. `NodePool<T>` allocates its fixed vector once, maintains a free-list of `NodeIndex` values, returns `PoolExhausted` when full, and tracks high-water use. It avoids one allocation per resting order. Intrusive doubly linked lists are also real current code: `next` and `prev` live in `OrderNode`, and a price level owns head/tail indices. `unlink` updates neighbors and level aggregates; removal erases an empty level and returns the node to the pool.

The order-ID index is currently `std::unordered_map<OrderId, NodeIndex>`, reserved at construction. It is not Robin Hood hashing or a custom open-addressing table. The level store is currently `std::map`, not a sparse ladder array or bitmap. A new price level can allocate a map node, so the precise statement is “fixed pool allocation for orders and reserved index capacity,” not “no allocation on every mutation.” This honesty is more valuable than reciting a low-latency checklist.

`replace_order` deserves an explicit semantic caveat. The implementation validates the new ID, price, and quantity, then removes/reuses the old membership and appends the replacement to the relevant level tail; side is retained. That models a delete-and-add priority loss. A real venue may retain priority for certain replaces. Ask before encoding a rule. If priority retention is required, the data model and operation must preserve position rather than unconditionally moving to tail.

`top_of_book()` derives best bid/ask and their aggregate quantities/order counts. `depth(levels, out)` produces bounded aggregate levels. A `MutationResult` tells the caller side, price, event quantity, remaining quantity, and whether order/level removal occurred. This separates book mechanics from publication policy: `FeedHandler` decides whether a top change, depth update, or book update should be emitted.

### Invariants

The invariants are the real book design. They are named in `book_invariants.hpp` and checked by `book::check_invariants` in tests.

| ID | Invariant | Enforcement and test significance |
| --- | --- | --- |
| I1 | Every live order ID occurs exactly once in the order index. | Add rejects duplicates; removal erases index; checker compares reachable nodes and index. |
| I2 | Every live order belongs to exactly one price level whose side and price match the node. | Insert/unlink use side-selected maps; checker validates ownership attributes. |
| I3 | A level's total quantity and order count equal the sum/count of its nodes. | Every partial/full mutation updates aggregates; checker recomputes them. |
| I4 | Empty levels are erased. | Full removals erase the level; stale empty levels cannot become best price. |
| I5 | Best levels are nonempty; best bid is largest key and best ask smallest key. | Ordered maps and I4 make top-of-book derivation valid. |
| I6 | All live quantities are positive. | Add/replace reject zero; cancel/execute guard underflow. |
| I7 | Each level's doubly linked FIFO list has valid head/tail, no cycle, and matching length. | Intrusive link mutations are checked after churn/corruption tests. |
| I8 | A non-`Ok` book operation leaves the book unchanged. | Validate first and test failed adds/cancels/replaces as no-op state transitions. |

`InvariantReport` also exposes concrete flags including `OrderIndexSizeMismatch`, `OrderNotInIndex`, `OrderIndexMismatch`, `OrderPriceMismatch`, `OrderSideMismatch`, `LevelQuantityMismatch`, `LevelCountMismatch`, `EmptyLevelPresent`, `ZeroQuantityOrder`, `BrokenLinkedList`, `PoolAccountingMismatch`, and `CrossedBook`. `structurally_sound` deliberately treats crossed book separately: a crossed best bid/ask may be market-data or synchronization evidence, whereas a broken linked list is an internal structural failure.

### Evolution ladder

| Technique | Status in this repository | Benefit | Cost / condition for adopting |
| --- | --- | --- | --- |
| Fixed `NodePool` | Implemented | Predictable order-node allocation and bounded capacity. | Must size per instrument; pool exhaustion is an explicit event. |
| Intrusive FIFO lists | Implemented | O(1) append/unlink without per-node list allocation. | Higher invariant burden; use checker/tests. |
| `std::unordered_map` order index | Implemented | Direct order-ID lookup with reserved capacity. | Hash behavior/cache layout may hurt tail latency. |
| Robin Hood or custom open-addressing index | Documented, not implemented | Better locality and controlled probe behavior. | Must solve deletion/tombstones, sizing, and adversarial keys. |
| Ordered `std::map` levels | Implemented | Simple best-price lookup and sparse price support. | Pointer chasing and allocation on new levels. |
| Sparse price ladder / array of levels | Documented, not implemented | Fast direct level access for bounded tick ranges. | Wasteful or impossible for wide/sparse prices. |
| Bitmap best-price search | Documented, not implemented | Fast next occupied level in an array ladder. | Requires bounded indexed range and careful update logic. |
| Per-instrument sharding | Documented, not implemented | Scales independent instruments across cores. | Changes consumer ordering, recovery, and routing contracts. |
| Cache-line layout/prefetch/branch-free updates | Documented, not implemented | Potentially improves measured hot cache-miss/branch tails. | Easy to make code opaque with no net benefit; benchmark first. |

The right evolution depends on measured profile shape. If order lookup dominates and the order universe is bounded, a flat open-addressing index is plausible. If price range is tight and ticks are dense, a ladder/bitmap is plausible. If workload is sparse or dynamic, the current map buys clarity. Never replace a data structure merely because an HFT article used it.

## 10. Publishing and routing

Publishing starts with an ownership rule: **no reference into mutable book internals crosses an ownership boundary.** A `NodeIndex`, `OrderNode&`, map iterator, or span into the book cannot outlive a later feed mutation. The publisher receives values: `TopOfBook`, `DepthSnapshot`, and `BookUpdate`. `DepthSnapshot` has fixed `kMaxDepthLevels == 8`; a configured request is bounded by this representation. The values include enough identity, sequence, and stale state for a consumer to make an explicit decision.

`MarketDataPublisher` provides `on_top_of_book`, `on_depth`, and `on_book_update`. The default design is direct synchronous dispatch on the feed thread. It is the lowest-latency and simplest option only under a strict contract: subscribers do not block, lock contended resources, allocate unpredictably, write logs, wait on I/O, or retain invalid references. `NullPublisher` is a no-op. `FanoutPublisher` has a fixed non-owning subscriber capacity of eight. `RecordingPublisher` is a test fake and intentionally records copies, so it is not a hot-path performance model.

`FeedHandler` compares current and last published top-of-book and emits top only when changed, including stale state. It may publish bounded depth if configured, and it can emit `BookUpdate` for each applied message. A deep-level mutation can therefore cause a book update but no top-of-book/depth change. This is an intentional distinction between event completeness and latest displayed state.

An optional `SpscRing<T, Capacity>` is available as a building block. It requires trivially copyable `T`, power-of-two capacity, uses one empty slot (usable capacity is `Capacity - 1`), returns false and increments a drop counter when full, and uses release/acquire synchronization with padded producer/consumer state. It is not installed as the default feed pipeline. A caller choosing it must define queue-full behavior and who owns the copied value.

The full-queue branch is intentionally short and is taken directly from `publish/spsc_ring.hpp`:

```cpp
const std::size_t w = write_index_.load(std::memory_order_relaxed);
const std::size_t next = (w + 1) & kMask;
if (next == read_index_.load(std::memory_order_acquire)) {
    ++drops_;  // producer-private counter, no synchronisation needed
    return false;
}
slots_[w] = value;
write_index_.store(next, std::memory_order_release);
```

This proves only the ring's SPSC publication edge; it does not authorize sharing book nodes across threads.

Conflation is a valid consumer policy when a consumer wants the newest top-of-book or depth state rather than every event. The current ring drops newest on full; it does not implement overwrite-oldest conflation. An explicit latest-value slot or versioned per-instrument snapshot can be appropriate for a UI-like consumer, but it is wrong for a consumer that needs every execution or exact event order. Describe conflation as a declared semantic loss, not a transparent performance optimization.

An event router and the Disruptor pattern are not synonyms. A router decides which subscriber receives which event and enforces ownership/filtering policy. A Disruptor-style ring is a particular sequenced, preallocated inter-thread publication structure with cursor and gating semantics. Neither term automatically solves slow consumers, ordering across instruments, recovery, or lifetime. Building a generic MPMC framework here would be a mistake: the initial feed has one writer, a small known subscriber set, and stronger value in proving sequence/book correctness. General MPMC adds contention, memory-ordering surface area, unbounded policy questions, and a large test burden before there is evidence it is needed.

## 11. Concurrency, ownership, and threading model

The current core is single-threaded by design for the mutation path. One feed handler owns and mutates its sequence tracker, recovery state, instruments, books, order-owner map, last published top state, and metrics. That makes the sequence “validate, classify, mutate, publish” naturally ordered without locks. It also ensures an order cannot be concurrently unlinked while a level aggregate is read by the same writer.

The source buffer belongs to `DatagramSource` and its span remains valid only until the next `next` call. The decoder creates values before state crossing. `FeedHandler` owns its book collection and `unique_ptr` books to keep book object addresses stable; it borrows publisher, clock, and optional recovery source. Publisher values are copies, so they have independent lifetime. These are not incidental C++ details: they are the lifetime proof.

A production evolution can use a dedicated receive/feed core and separate consumer cores. Keep the single writer per book or shard; do not allow an arbitrary consumer to read intrusive lists concurrently. Options include direct callbacks on the same core, immutable value copies sent over SPSC queues, or read-optimized snapshots with a deliberately specified memory-ordering protocol. Each option changes latency, loss policy, and freshness semantics.

Do not casually split decoding and mutation across threads. It can help only if decode work is measured as the bottleneck and if the handoff preserves sequence order, packet atomicity, backpressure, and recovery barriers. A queue between stages turns every gap transition into a flushing/epoch problem. The single-threaded baseline is not unsophisticated; it is the easiest architecture to reason about under loss.

The SPSC ring's release/acquire operations are sufficient only for its producer/consumer ownership model. They do not make the `OrderBook` multi-reader safe. Memory ordering is a property of a complete protocol: which memory is written before a release, which reader observes an acquire, whether a slot can be reused, and how shutdown works. State that you would use thread sanitizer and stress tests, but that no unit test alone proves a custom memory-ordering argument on all target hardware.

## 12. Measurement and observability

Low latency without accounting is anecdote. The repository exposes `metrics::FeedMetrics` as counters and coarse process-latency accumulators. Counters should first answer whether the system is correct and available; only then should they answer whether it is fast. An excellent dashboard distinguishes a malformed packet, a duplicate, a sequence gap, a rejected order mutation, recovery activity, and a slow output consumer. Lumping them into “errors” hides the action required.

| Group | Actual counter names | Question answered |
| --- | --- | --- |
| Packet outcomes | `packets_received`, `packets_applied`, `duplicate_packets`, `gap_events`, `missing_packets_total`, `malformed_packets`, `suppressed_packets` | Did each live incoming packet have one classified outcome? |
| Decode/message activity | `messages_decoded`, `messages_applied`, `unknown_messages`, `malformed_messages`, `trades_observed`, `instruments_defined` | What did the protocol layer observe and accept? |
| Book failures | `book_errors`, `duplicate_order_ids`, `unknown_order_ids`, `pool_exhaustions` | Is local reconstruction rejecting exchange-reported effects or hitting capacity? |
| Recovery | `recoveries_started`, `recoveries_succeeded`, `recoveries_failed`, `snapshot_packets_applied`, `replay_packets_applied` | Are gaps repaired and how much work did repair require? |
| Publication | `top_of_book_published`, `depth_published`, `book_updates_published` | Which external views are actually emitted? |
| Handler timing | `process_latency_ns_sum`, `process_latency_samples`, `process_latency_ns_max` | What is coarse handler elapsed time per measured sample? |

For live input, the useful packet-accounting identity is:

```text
packets_received
  == packets_applied
   + duplicate_packets
   + gap_events
   + malformed_packets
   + suppressed_packets
```

Treat this as a diagnostic identity with clearly defined scope, not algebraic decoration. Recovery packet counts are separately tracked by `snapshot_packets_applied` and `replay_packets_applied`; they are not silently mixed with live packet outcomes. Similarly, adapter `transport_drops()` is a transport-side cumulative signal and is not automatically a `FeedMetrics` field. If the identity fails in an integration, first determine whether a new outcome path failed to increment its counter or whether input scope was mixed.

`FeedHandler::on_datagram` measures its own processing interval using the injected `Clock`: it samples before and after processing and accumulates sum, sample count, and maximum. `SteadyClock` is the normal implementation; `ManualClock` makes tests deterministic. This timing is deliberately narrow and coarse. It does not compute p99/p99.9, it does not include an exchange transmit timestamp, and it does not automatically use `DatagramMetadata::receive_timestamp`. Do not report its mean as wire-to-strategy latency.

A mean hides tail behavior. A p99 can hide a p99.9 event that matters during opening bursts. A maximum is sensitive to rare scheduler or logging events but still useful as a canary. Production measurement should use a histogram appropriate to the cardinality/budget and report percentile, sample count, load level, loss, and clock source together. A “p99 = 5 microseconds” claim without packet rate, processor isolation, timestamp locations, and coordinated-omission treatment is not actionable.

Coordinated omission is particularly dangerous when measuring only work that the handler begins after being scheduled. If an overload delays the next receive or callback, the measurement may omit the waiting period because no sample begins until work resumes. Measure arrival-to-publication where possible, count queue occupancy/drops, generate controlled load independently of the consumer, and examine inter-arrival gaps. A software timestamp taken when the kernel posts a datagram and an application timestamp taken after the process runs answer different questions; label them.

`clock_gettime` through a steady clock is portable and easy to reason about but can cost more than a cycle counter. `RDTSC`/`RDTSCP` can offer finer local timing, yet it requires a stable invariant TSC, core migration control or auxiliary-core checks, serialization discipline, and calibration to nanoseconds. On multi-socket or poorly synchronized systems it can mislead. A NIC hardware timestamp can be closer to wire arrival but needs PTP/clock-domain correlation. Start with the clock that answers the decision at hand; do not replace a correct timestamp with a fast but invalid one.

Observability should also expose feed state and trust. A consumer seeing a `TopOfBook` marked stale must not accidentally trade on it. Operators need recovery attempt count, requested range, snapshot boundary, replay gap, source endpoint/leg, and transport drop deltas. The current metrics are a good core; production dashboards can add these without turning the hot mutation path into a logging framework.

## 13. Testing strategy

The test strategy follows the component boundaries. Determinism is a performance feature for engineering: if a malformed packet or recovery stitch fails only under a live socket, the test does not isolate the reason. The core is designed to run with `FakeDatagramSource`, `FakeByteStreamSource`, `FakeRecoverySource`, `RecordingPublisher`, and `ManualClock`. Linux sockets are optional adapters, not a prerequisite for validating decoder, sequence, book, or recovery logic.

| Test area | Examples present in the project | Property being established |
| --- | --- | --- |
| Byte order / decoder | `test_byte_order`, `test_decoder` | Big-endian field handling, header lengths, known and unknown message behavior, malformed input rejection. |
| Sequence | `test_sequence_tracker` | First, in-order, duplicate, gap, and expected-sequence behavior. |
| Stream framing | `test_stream_framer` | One-byte partial reads, multi-message chunks, close/would-block, invalid length, and bounded buffer behavior. |
| Instruments | `test_instrument_map` | Capacity, duplicate/unknown IDs, stable dense mapping, state updates. |
| Book operations | `test_order_book`, `test_node_pool` | Adds, partial/full reductions, deletes, replaces, FIFO, depth, pool capacity, and churn. |
| Invariants | `test_book_invariants` | Structural checker catches deliberately corrupted index/list/aggregate conditions. |
| Ring | `test_spsc_ring` | Functional queue behavior and a dedicated two-thread use case. |
| Recovery / integration | `test_recovery`, `test_end_to_end` | Gap stops trust, snapshot/replay stitch, retries/timeouts in controller, publication and recovery flow. |

The book invariant checker is a test oracle, not merely a debug convenience. After every randomized or table-driven mutation sequence, call `book::check_invariants` and assert structural soundness. Then separately assert the externally visible top, depth, order count, and expected error statuses. This catches errors where the final best price looks plausible while a tail pointer, aggregate, or free-list accounting is broken. Invariant I8 should be tested by snapshotting observable state, invoking a failing operation such as duplicate add, unknown cancel, zero quantity, underflow, or invalid replace, and proving no state changed.

Use table-driven decoder tests for every message type and corruption class: header shorter than 20 bytes; wrong magic/version; declared payload too large or mismatched; message header truncated; body truncated; zero/undersized declared length; count mismatch; malformed known length; and safe unknown type. The target is that an input byte sequence gives a deterministic `Status`, never undefined behavior or a partially advanced parser. Fuzzing is a natural next layer, with assertions that decode terminates within bounded work and does not mutate after failed prescan.

`ManualClock` makes timeout and handler-timing tests independent of wall time. Advance it precisely to just before and just after the recovery deadline, then assert controller state. It also prevents tests from becoming flaky when a host is busy. The live demo, `apps/demo_replay.cpp`, is useful as a readable scenario: it exercises ordinary packets, duplicate suppression, a gap, snapshot/replay recovery, resumed live flow, and a trade. It is not a replacement for assertions.

Unit tests have limits. A unit test can show that the SPSC implementation typically moves values between two threads; it cannot prove a memory-ordering proof for every compiler, CPU, optimization level, or future code change. The tests themselves appropriately note that limitation. Use reasoning about release/acquire ownership, thread sanitizer, high-iteration stress testing on target architectures, and code review. Likewise, a fake socket proves parser behavior but not NIC driver configuration or exchange multicast reachability.

Replay testing should be a production-grade acceptance layer. Preserve captured sessions or sanitized binary fixtures together with expected outcomes: packet/malformed counts, gaps, recovery transitions, final top/depth, and selected L3 order identities. Re-run them deterministically after decoder or book changes. Vary delivery by duplicating packets, omitting ranges, splitting recovery stream bytes into arbitrary chunks, and injecting transport-overflow indicators. The current repository provides fakes and a replay-style demo rather than a full pcap ingestion tool, so describe captured-session replay as the next testing evolution, not as an implemented facility.

Property testing is especially suitable for the L3 book. Generate legal adds, then legal partial reductions/deletes/replaces, retain a simple reference model, and compare depth/order state after each action. Generate invalid operations as well and require I8. Be mindful that a simplistic reference model can share the same mistaken semantics; use it to complement, not replace, named invariants and hand-designed cases around FIFO and replace priority.

## 14. What I Would Implement in a 60-Minute Coding Round

Time-boxed implementation rewards a vertical slice with visible invariants. Announce what you will deliver and what you will stub. The sequence below assumes an interviewer asks for inbound market data and a small L3 book, not a production NIC stack.

### Minute 0-5: contract and assumptions

Say out loud: “I will model exchange-published events, not implement matching. One writer owns the book. Packet sequence is monotonic and a gap makes state untrusted. Prices are integer ticks. I will first support add, cancel/execute reduction, delete, top-of-book, and explicit errors.” Ask whether replace loses priority and whether order IDs are global. If unanswered, state the assumption and write it beside the code.

Define compact aliases and enums: `OrderId`, `Price`, `Quantity`, `Side`, `Status`. State that `Price` is integer ticks, not `double`. Define a small `Order` and `Level` representation. Avoid templates, allocator policies, or thread pools until the happy/failure path exists.

### Minute 5-20: data model and add

Implement a book with order ID lookup and bid/ask price levels. In an interview, `std::unordered_map` plus ordered maps/lists is an acceptable correct baseline. If writing an index-based pool is feasible, explain the capacity advantage; otherwise state it as the production evolution. Make add validate nonzero quantity, valid price policy, and duplicate ID before mutation. Append to FIFO tail, update aggregate quantity and count, and derive top from ordered levels.

Say: “My invariant is that every live order is in exactly one index entry and one price-level FIFO list; level aggregate equals the sum of its orders.” That one sentence helps the interviewer understand why you update several structures together.

### Minute 20-35: reductions, delete, and error safety

Implement cancel/execute as quantity reduction on an existing ID. Reject unknown ID, zero quantity, and underflow. On full reduction, unlink, erase index, and erase the level when empty. Implement delete as the full removal path. Reuse one unlink helper to reduce divergence. State that a failed operation does not alter book state—this is I8 in the repository.

If time permits, implement replace as delete-and-add priority loss only after stating that actual venue rules may differ. Do not casually retain FIFO position without a clarified rule. If replace is not required, stub it with an explicit status or describe its validation and atomic update plan rather than implementing it incorrectly.

### Minute 35-45: packet and sequence skeleton

Add a minimal fixed-header parser that validates available length before every load. If protocol details are supplied, use explicit big-endian reads, not packed struct casts. Maintain `expected_sequence`; classify equal as apply, below as duplicate, above as gap. On gap, return `SequenceGap`, mark the book untrusted, and do not apply later incremental messages. State that recovery is intentionally stubbed as `request_snapshot(from_sequence)` because continuing is worse than stopping.

### Minute 45-55: publication and tests

Return or callback with an owning top-of-book value, not a pointer into a level/list. Write tests or demonstrate examples for: add two bids/asks; partial cancel; full execution/remove; duplicate ID; unknown cancel; top changes; duplicate packet; and gap suppresses later mutation. If available, add an invariant checker in debug/tests.

### Minute 55-60: summarize and evolve

Summarize correctness before performance: bounded parser, one-writer state, no double apply, gap stops trust, owned publication. Then say what is deliberately stubbed: snapshot/replay session, batch receive, custom pool/index, fan-out queues, telemetry histograms, and hardware timestamping. Tie each to a measurement or venue requirement. This is stronger than claiming a half-written DPDK transport is “almost done.”

A concise implementation excerpt can show the desired posture:

```cpp
Status apply_incremental(const SeqNum sequence, const FeedMessage& message) {
    if (sequence != expected_sequence_) {
        trusted_ = false;
        return sequence < expected_sequence_
            ? Status::DuplicatePacket
            : Status::SequenceGap;
    }

    const Status status = apply_message(message);
    if (status == Status::Ok) {
        ++expected_sequence_;
    }
    return status;
}
```

This is illustrative interview code, not a claim that it reproduces the repository's packet-range tracker. In the actual code `SequenceTracker` accounts for packet `message_count`, channels, and zero-message packets. The key behavior remains: no mutation of a later incremental range after an unreconciled gap.

## 15. How I Would Evolve This for Production

Production evolution should be staged by risk and measurement. Each stage preserves the core trust contract and adds only one new class of complexity at a time.

| Stage | Change | Why / measurement required | New risk to control |
| --- | --- | --- | --- |
| 1. Correct baseline | Keep current single writer, explicit statuses, fakes, bounded decoder, invariants. | Must pass deterministic loss/recovery and book tests first. | False confidence from only happy-path tests. |
| 2. Operational visibility | Export counters, state, transport overflow deltas, recovery reason/range, histogram latency. | Needed to distinguish packet loss, parser errors, and overload. | Telemetry allocation/logging on the feed core. |
| 3. Live recovery integration | Adapt TCP bytes through bounded `StreamFramer` into controlled recovery packets; enforce controller deadlines. | Justified when real recovery endpoint semantics are known. | Blocking, head-of-line stalls, replay/live boundary error. |
| 4. Host tuning | Pin feed core, align NIC/RSS/IRQ/NUMA, tune socket buffers/batch size. | Justified by scheduler, syscall, or queue-overflow evidence. | Starving other work or creating misleading benchmark conditions. |
| 5. Consumer isolation | Add SPSC queues or immutable snapshots for identified slow consumers. | Justified by measured callback cost/backpressure. | Queue-full policy, stale data, ownership mistakes. |
| 6. Data-structure specialization | Replace index/level structures based on profile and price/order distributions. | Justified by cache-miss/probe/profile evidence. | Semantic regressions, capacity cliffs, opaque code. |
| 7. Kernel-bypass evaluation | Prototype AF_XDP/DPDK or hardware timestamps behind same source contract. | Justified only when kernel/network stack dominates tail. | New memory lifecycle, polling, deployment, and observability work. |

First, make state externally visible. `FeedState`, `book_trusted`, sequence expected value, stale publication, and recovery counters should be queryable without requiring an operator to infer trust from logs. Add a bounded histogram for processing timing but ensure its update does not introduce locks or allocation. Record a timestamp point taxonomy: NIC arrival if available, kernel receive, application receive, decode complete, book mutation complete, and consumer handoff. Then report which span a dashboard calls “latency.”

Second, complete recovery integration. The current reusable pieces are good: `TcpRecoveryClient`, `ByteStreamSource`, `StreamFramer`, `RecoveryController`, and `RecoverySource`. A production adapter must connect them without letting arbitrary partial bytes mutate the book. It should frame bounded messages/packets, meet heartbeat and attempt deadlines, reconnect with bounded backoff, and serialize the snapshot plus replay barrier with live ingress. The recovery controller timeout must be driven by the actual progress loop, not merely exist as a tested method.

Third, tune Linux only after baseline data. If `SO_RXQ_OVFL` rises during bursts, check buffer sizes, scheduling, CPU pinning, NIC ring/RSS assignment, and how long the feed thread spends in callbacks. If syscalls dominate, compare `recvmmsg` batch sizes under representative burst distributions. If tail latency correlates with migrations, isolate/pin the core and route IRQs. Measure power and opportunity cost: busy polling may improve microseconds while consuming a dedicated core.

Fourth, isolate consumers. Start with direct dispatch to an explicitly nonblocking strategy if that is the actual topology. When an analytics recorder or UI creates jitter, give it a bounded SPSC handoff and an explicit drop/conflation policy. Do not put loss-sensitive execution updates and latest-state UI updates behind one generic queue policy. Consumer requirements determine whether drops are unacceptable or correct.

Fifth, specialize the book only with workload evidence. Profile order lookup, level lookup, new-level allocations, cache misses, branch misses, and per-instrument skew. A custom Robin Hood index may improve locality for a known bounded order cardinality; it also needs deterministic overflow and deletion behavior. A price ladder plus bitmap is compelling only when tick range is bounded and occupancy warrants memory. Per-instrument sharding is compelling only when incoming channels and consumer order constraints permit it. Make every optimization pass the same invariant and replay suite.

Finally, evaluate hardware timestamps and kernel bypass as a platform project. Hardware timestamp usefulness depends on NIC capability, timestamp delivery, PTP synchronization, and a consumer that can act on the result. DPDK or `AF_XDP` changes buffer ownership and polling loops; preserve an adapter interface that still presents bounded datagrams plus metadata. The architecture's success criterion is that an aggressive receive path cannot bypass sequence, recovery, or ownership rules.

## 16. Common Interview Mistakes

1. **Calling the local L3 book a matching engine.** Correction: say the exchange matches; this feed reconstructs exchange-published resting orders and effects. It never selects a counterpart or creates an execution.
2. **Using `double` for price.** Correction: use integer ticks plus `price_scale`; equality and level identity must be exact.
3. **Assuming UDP packet arrival means correctness.** Correction: UDP has no delivery, ordering, or duplicate guarantee; sequence classification and recovery establish trust.
4. **Continuing after a gap “and logging it.”** Correction: mark stale/untrusted, suppress ordinary incrementals, recover snapshot plus contiguous replay.
5. **Advancing expected sequence over a gap.** Correction: retain the hole; otherwise recovery request/range accounting becomes ambiguous.
6. **Applying duplicate packets twice because A/B legs are independent.** Correction: arbitrate in one logical sequence domain and let the later copy be `Duplicate`.
7. **Treating a TCP `read` as one message.** Correction: use bounded framing; support partial header/body and multiple messages per read.
8. **Allowing a declared length to allocate a buffer.** Correction: bound the framer and reject lengths outside capacity.
9. **Casting network bytes to packed structs.** Correction: use explicit endian loads with bounds checks; do not rely on alignment/layout/host endian.
10. **Mutating messages before validating entire packet framing.** Correction: prescan declared message boundaries/count so malformed trailing bytes cannot partially apply a packet.
11. **Claiming all packet semantics are transactional.** Correction: distinguish framing atomicity from individual semantic book rejection; state I8 for each book operation.
12. **Forgetting zero-message packets.** Correction: state whether heartbeats consume sequence; here `message_count == 0` does not advance expected.
13. **Ignoring replace priority semantics.** Correction: ask the venue. Current behavior is delete-and-add style tail placement; it is not universal.
14. **Publishing a pointer or reference to a level/node.** Correction: publish owning `TopOfBook`, `DepthSnapshot`, or `BookUpdate` value data.
15. **Assuming a `std::map` book is allocation-free.** Correction: node pool removes per-order allocation, but a newly created map level can allocate.
16. **Optimizing to DPDK before measuring.** Correction: expose loss/timing, tune host placement, then evaluate bypass only for a measured kernel bottleneck.
17. **Using a generic MPMC bus for one producer and a few known consumers.** Correction: direct dispatch or SPSC is simpler; define slow-consumer policy first.
18. **Equating a router with Disruptor.** Correction: routing is delivery policy; a Disruptor is a particular sequenced ring design. Neither is automatically correct.
19. **Using locks around every book operation to be “safe.”** Correction: a single writer makes mutation ordering explicit; queues/snapshots create safe reader boundaries.
20. **Promising lock-free without defining ownership and memory order.** Correction: state producer/consumer slots, release/acquire edges, reuse rule, and shutdown behavior.
21. **Reporting mean latency as low latency.** Correction: report percentile, load, timestamp points, coordinated omission, and drops.
22. **Mixing kernel drop counters with protocol gaps.** Correction: observe both; they identify different loss evidence and current metrics keep them separate.
23. **Treating a halt as obviously a book clear.** Correction: clarify venue semantics. `SystemStatus` updates state; whether orders remain is a policy.
24. **Sizing pools from average load.** Correction: size from peak plus recovery/burst requirements, expose `PoolExhausted`, and decide escalation behavior.
25. **Making recovery a background thread with no barrier.** Correction: define how snapshot, replay, live packets, and pending queues are ordered; preserve one authoritative writer.
26. **Claiming fakes prove production networking.** Correction: fakes prove deterministic parser/state logic; integration and hardware tests prove deployment behavior.
27. **Ignoring unknown protocol types.** Correction: skip only structurally valid length-delimited unknown messages and count them; incompatible semantics may still require a version policy.
28. **Implementing every message before any tests.** Correction: build add/reduce/delete/top/sequence/gap vertical slice and test invariants; extend deliberately.
29. **Using crossed best prices to auto-match local orders.** Correction: publish/flag it as a data-quality or synchronization condition; never fabricate exchange matching.
30. **Confusing stale with absent.** Correction: define consumer contract. A stale `TopOfBook` can be visible and explicitly marked, or suppressed; it cannot masquerade as current.

## 17. Glossary

**A/B feed** — Two redundant delivery legs for one logical exchange feed. Redundancy improves loss tolerance only when deduplicated and sequenced in one logical domain.

**Aggregate level** — Quantity and order count at one price, derived from the individual L3 resting orders at that price.

**Book trusted** — Consumer-facing indication that the local reconstruction is in a synchronized state under its sequence/recovery assumptions. It is not a guarantee of future market validity.

**Conflation** — Intentional replacement or omission of intermediate updates so a consumer receives the newest state. Valid for some state consumers, invalid for consumers requiring every event.

**Datagram** — A complete UDP message boundary. It can be lost, duplicated, or reordered, but it is not a TCP byte stream.

**Dense index** — A compact stable index assigned by `InstrumentMap` to place per-instrument structures in vectors.

**Exchange-reported effect** — An add, cancel, delete, replace, execution, or trade fact published by the venue. The feed applies it locally and does not originate it.

**FIFO level** — The order list at one price whose head/tail preserve local reconstructed arrival/priority order according to venue semantics.

**Framing** — Recovering complete protocol messages from bytes and validating boundaries/declared lengths before decoding fields.

**Gap** — A packet range begins after the next expected sequence. It invalidates incremental trust until recovery completes.

**I1-I8** — The named `OrderBook` invariants: index uniqueness, level membership, aggregate correctness, empty-level removal, best-price validity, positive quantities, linked-list integrity, and failed-operation no-op behavior.

**ITCH-inspired** — A design influence: compact binary market-data messages and order events. MDF/1 is an original project protocol, not real NASDAQ ITCH.

**L3 book** — A market-data reconstruction containing individual resting orders, not merely aggregated price/size levels. It can derive L2-style depth.

**Matching engine** — Exchange-side authoritative component that applies matching/priority rules and determines executions. It is explicitly outside this feed's scope.

**MDF/1** — The original versioned binary market-data format implemented by this repository, with a 20-byte packet header and length-delimited messages.

**Node pool** — Fixed-capacity storage that hands out/reclaims index-addressed order nodes, avoiding per-order heap allocation.

**Packet prescan** — Validation of all message length boundaries and count in a payload before applying any of its messages.

**Price scale** — Instrument metadata defining how integer price ticks are interpreted/displayed. The book still compares integer ticks exactly.

**Recovery stitch** — The act of applying snapshot state, setting expected sequence to `snapshot_last_sequence + 1`, and applying contiguous replay before restoring trust.

**SPSC** — Single-producer/single-consumer. The ownership model assumed by `SpscRing`; it does not make a book generally thread-safe.

**Stale** — A published state label indicating the displayed local data is not currently trusted after a gap/recovery transition. It must be explicit to consumers.

**Top of book (TOB)** — Best bid and best ask with their aggregate quantities/order counts; it is derived from the local reconstructed levels.

**Transport overflow** — Kernel receive-queue loss indicated on Linux by `SO_RXQ_OVFL`. It is operational evidence distinct from protocol-level sequence classification.

**Trusted incremental application** — Applying live updates only while `RecoveryController` is synchronized and sequence is contiguous. It is the central safety rule for this design.
