# Outbound Exchange Gateway — IMC Design & Implementation Prep

This project is a compilable, tested vertical slice of an outbound exchange
gateway, built to match a 2-hour design-and-implement interview (1h design,
1h implementation) for a connectivity-team C++ role. Build it with:

```bash
g++ -std=c++20 -Wall -Wextra -Iinclude -o demo src/main.cpp && ./demo
```

or via CMake (`cmake -S . -B build && cmake --build build && ./build/demo`).

All 29 assertions in `src/main.cpp` pass. Every header can also be read and
implemented in isolation — that's the point of the split.

## 1. Is this likely to be asked?

Short answer: yes, plausibly, especially for a **connectivity team** role.
IMC's software-engineering loop is consistently reported to center on
low-latency systems design — order books/matching engines, market data
feed handlers, and message queues/backpressure under strict latency
constraints — rather than generic web-scale system design questions
([TechPrep](https://www.techprep.app/blog/imc-trading-interview-process),
[JobMentis](https://www.jobmentis.com/en/interviews/imc),
[HackerPrep](https://hackerprep.io/blog/imc-swe-interview-prep-2026)). A
connectivity-specific writeup explicitly calls out "binary protocols,
sequencing, replay, fanout/backpressure" as the domain flavor for exchange
connectivity roles ([HackerPrep](https://hackerprep.io/blog/imc-swe-interview-prep-2026)).
The matching engine / order book is the *most* commonly reported final-round
prompt ([Taro](https://www.jointaro.com/interviews/companies/imc-trading/experiences/c-software-engineer-netherlands-september-1-2021-no-offer-positive-b64f6c35/),
[techinterview.org](https://www.techinterview.org/post/3233476458/imc-trading-interview/)),
but an outbound gateway is a natural adjacent/alternative prompt for a
connectivity team specifically, since it's the component that team owns
day to day. Treat it as a strong secondary possibility, not a certainty —
prepare the matching engine as your primary scenario and this as your
second.

## 2. Is the diagram complete and correct?

Your original diagram is good and names the right components. One material
gap: it has no explicit **inbound path**. A gateway that only sends cannot
safely manage order state, sequencing, or recovery, because all of those
depend on consuming exchange acknowledgements, rejects, fills, cancel
confirms, and session-level messages (Logon/Logout/Heartbeat/ResendRequest).
Real FIX-style sessions maintain independent sender/receiver sequence
series and detect gaps by comparing a received `MsgSeqNum` against the
locally tracked "next expected" value
([FIX session mechanics](https://medium.com/@farjad.ajfa.khan0/the-backbone-of-the-electronic-financial-system-fix-bd79d5280aa7)).

Revised diagram to use on the whiteboard:

```
Strategy / OMS threads (many)
        |
        v  submit(OrderCommand)   [bounded MPSC ingress]
+---------------------------------------------------------+
|                     ExchangeSession                     |
|              (single owner/event-loop thread)           |
|                                                           |
|  CommandIngress (MPSC ring)      SessionStateMachine     |
|  Inbound decoder/dispatch  <---  OrderStateStore          |
|                                   SequenceNumberManager    |
|                                   OutboundScheduler        |
|                                     - Priority queues      |
|                                     - Coalescing index     |
|                                     - HierarchicalRatePolicy|
|                                     - BackpressurePolicy   |
|                                   MessageEncoder           |
|                                   ITransportWriter         |
|                                   HeartbeatController      |
|                                   OutboundJournal          |
|                                   ReconciliationEngine     |
+---------------------------------------------------------+
        |                                   ^
        v  encoded bytes                    | decoded inbound events
Exchange order-entry connection (TCP/FIX/OUCH/binary)
```

**Key design decision — single-writer ownership:** many strategy/OMS/risk
threads may submit commands, but exactly one thread owns session state,
order state, sequencing, scheduling, encoding, and the socket. That thread
also applies inbound exchange messages. This removes the need for locks
around the most correctness-sensitive state, at the cost of that thread
being a serialization point (acceptable — it mirrors how real gateways are
built).

## 3. Will you have to implement all of this in the second hour?

No. Interviewers expect a **vertical slice**, not a production system.
Build, in order of priority:

1. `OrderCommand` + enums/ids (`types.hpp`, `order_command.hpp`)
2. A fixed-capacity command queue (`ring_buffer.hpp`)
3. `TokenBucket` with an injected clock (`token_bucket.hpp`)
4. `OutboundScheduler`: per-priority FIFOs, rate eligibility, cancel-before-new
   ordering, basic coalescing, explicit bounded-queue behavior
5. `OrderStateStore` with a small legal-transition set
6. `SequenceNumberManager`
7. A `MessageEncoder` stub that returns a testable `EncodedMessage`
8. A `FakeTransportWriter` that stores sent messages for assertions

Explicitly **out of scope** unless the interviewer asks:
real FIX/binary serialization, TCP/epoll partial-write handling, durable
journal/fsync strategy, resend/gap-fill semantics, reconnect + open-order
reconciliation, and multi-session routing. Say out loud that you know these
exist and briefly how they'd plug in — that demonstrates the same judgment
without spending your limited coding time on them.

## 4. Nomenclature and terminology

Avoid calling everything a "queue" and every throttling decision a "rate
limiter" — use names that expose the protocol and ownership model:

| Concern | Recommended name | Meaning |
|---|---|---|
| Client request | `OrderCommand` | Internal intent: new/cancel/replace/mass-cancel |
| Exchange wire message | `EncodedMessage` | Fully encoded byte buffer ready for transport |
| Outbound coordinator | `OutboundScheduler` | Selects the next eligible command under priority, rate, and coalescing rules |
| Gateway/session owner | `ExchangeSession` | Owns all per-exchange connection/session state |
| Order record | `OrderRecord` | One locally-owned order lifecycle record |
| Order lookup | `OrderStateStore` | Maps client/exchange order id to records; the *legality* gate |
| Session lifecycle | `SessionStateMachine` | Controls whether business traffic is legal right now |
| Sequence allocator | `SequenceNumberManager` | Allocates, tracks, and recovers protocol sequence numbers |
| Protocol serializer | `MessageEncoder` | Maps internal commands to exchange-specific wire bytes |
| Socket abstraction | `ITransportWriter` | Queues and flushes bytes to the kernel/DPDK transport |
| Rate limiter | `RatePolicy` / `HierarchicalRatePolicy` | Answers "eligible now?" and "eligible when?" |
| Coalescing map | `CoalescingIndex` | Finds a replaceable pending command for an order |
| Durability log | `OutboundJournal` | Write-ahead record for recovery, audit, replay |
| Reconciliation module | `ReconciliationEngine` | Compares local state against exchange state after reconnect |

"Order gateway" is sometimes used for the whole exchange-connectivity
component; "outbound gateway" specifically emphasizes the client-to-exchange
order-entry path. Say explicitly that the wire interface is
exchange-specific — FIX, OUCH, a proprietary binary protocol, or a native
multicast/TCP order-entry protocol — and that the architecture above is
protocol-agnostic; only `MessageEncoder` changes.

## 5. Container choices (your actual question: ring buffer vs vector vs std::queue?)

- **Ingress (producers → session thread):** `MpscBoundedRing<OrderCommand,N>`
  (`ring_buffer.hpp`). Many threads submit concurrently; the session thread
  is the sole consumer; a fixed-size ring makes overload observable and
  bounded, with **no allocation** on the hot path.
- **Reader thread → session thread (if the socket reader runs on its own
  thread):** `SpscBoundedRing<InboundEvent,N>`. One producer, one consumer —
  SPSC is simpler and cheaper than MPSC when only one producer exists. If a
  single-threaded event loop owns both reading and writing, skip this queue
  entirely and call `onInbound()` directly.
- **Never `std::queue` on the hot path:** it is not thread-safe, is
  node-based (an allocation per push unless you fight the allocator), and
  gives no bounded-backpressure semantics by itself.
- **`std::vector` alone is not a queue:** it's a preallocated container
  usable *inside* a single-threaded structure (e.g. as backing storage), but
  it is not itself concurrent and doesn't give you FIFO removal semantics
  for free.
- **Scheduler's per-priority queues:** `FixedFifo<PendingCommand,N>`
  (single-threaded, fixed capacity, supports `push_front` so a
  rate-limited command can be "put back" without losing its place). Given a
  small, finite number of priority levels, **prefer one FIFO array per
  priority over `std::priority_queue`**: priority levels are known ahead of
  time, FIFO-within-priority is fair and deterministic, and
  `std::priority_queue` doesn't support efficient removal/update for
  coalescing and may allocate unless you're careful with `reserve`.

## 6. Special explanations (as requested)

### OrderStateStore
Local source of truth for *this session's* interpretation of each order it
sent — not a firm-wide OMS, not an execution/accounting database. Two
orthogonal enums (`ExchangeOrderStatus`, `PendingAction`) avoid a
combinatorial explosion versus one giant enum (e.g. representing "Live with
a Cancel in flight" cleanly). Key invariants coded into `canSend()`:
a Cancel/Replace requires a known, non-terminal order; a second Cancel is
refused while one is already in flight; a fill can race a cancel
confirmation, so a `Filled` status is never overwritten back by a later
cancel ack (see `onCancelConfirmed`). See `order_state_store.hpp`.

### SessionStateMachine
Owns *connectivity/protocol lifecycle*, never individual orders. The
critical point to say out loud in the interview: **"TCP connected" is not
the same as "safe to send orders."** The session must also be logged on,
sequence-synchronized, and past any mandatory recovery step
(`canSendApplicationTraffic()` requires `Active`; `canSendSessionTraffic()`
is permitted in a wider set of states so Heartbeats/Logon/Logout/ResendRequest
can still flow during `Recovering`). See `session_state_machine.hpp`.

### SequenceNumberManager
Tracks two **independent** counters — `next_outbound` and
`next_expected_inbound` — mirroring how FIX's `MsgSeqNum` works: sender and
receiver sequence series are separate, and a gap is detected by comparing a
received sequence to the locally expected one
([FIX mechanics](https://medium.com/@farjad.ajfa.khan0/the-backbone-of-the-electronic-financial-system-fix-bd79d5280aa7)).
**The classic interview trap:** never increment/allocate the outbound
sequence when a command merely *enters* the scheduler — throttling,
coalescing, local rejection, or a disconnect can all mean it's never sent,
and an allocated-but-unused sequence creates a permanent gap from the
exchange's point of view. Allocate exactly once, at the moment of
committing to transmit: `validate → session/rate eligible → allocate
sequence → encode → journal → hand to transport → mark sent`. The manager
only detects `InOrder`/`GapDetected`/`DuplicateOrOld` — it does not decide
recovery policy; that's `SessionStateMachine` + a recovery module. See
`sequence_number_manager.hpp`.

### MessageEncoder
A pure function of (domain command, sequence, timestamp) → wire bytes. It
must not decide priority, rate-limit, own sequence numbers, mutate order
state, or write to a socket — keeping it a thin, swappable boundary between
your internal model and a specific protocol (FIX vs OUCH vs proprietary
binary). The `MessageEncoder` in this repo uses a toy fixed-offset binary
layout so the whole pipeline is testable end-to-end; explain in the
interview that a real FIX encoder builds the standard header
(`BeginString`/`BodyLength`/`MsgType`/`MsgSeqNum`/`SendingTime`), serializes
tag=value pairs with SOH delimiters, and appends a checksum, while a binary
protocol writes fixed fields at documented offsets with explicit
endianness — the surrounding architecture is unchanged either way. See
`message_encoder.hpp`.

## 7. File map

| File | Component |
|---|---|
| `include/types.hpp` | Ids, `Side`, `TimeInForce`, `CommandKind`, `Priority`, `RateClass` |
| `include/order_command.hpp` | `NewOrderRequest`/`CancelRequest`/`ReplaceRequest`/`MassCancelRequest`, `OrderCommand` |
| `include/ring_buffer.hpp` | `SpscBoundedRing`, `MpscBoundedRing`, `FixedFifo` |
| `include/token_bucket.hpp` | `TokenBucket` (`tryAcquire`, `retryAfter`, `refill`) |
| `include/hierarchical_rate_policy.hpp` | `HierarchicalRatePolicy`, `RatePolicyConfig`, `classifyCommand` |
| `include/coalescing_index.hpp` | `CoalescingIndex`, coalescing rule table |
| `include/backpressure_policy.hpp` | `BackpressureAction`, `BackpressurePolicy`, `SchedulerCapacity` |
| `include/outbound_scheduler.hpp` | `OutboundScheduler` (the "how to implement" focus) |
| `include/order_state_store.hpp` | `OrderStateStore`, `OrderRecord`, `ExchangeOrderStatus`, `PendingAction` |
| `include/session_state_machine.hpp` | `SessionStateMachine`, `SessionState`, `SessionEvent` |
| `include/sequence_number_manager.hpp` | `SequenceNumberManager`, `SequenceSnapshot` |
| `include/message_encoder.hpp` | `MessageEncoder`, `EncodedMessage` |
| `include/transport_writer.hpp` | `ITransportWriter`, `FakeTransportWriter`, `TcpTransportWriterSketch` |
| `include/heartbeat_controller.hpp` | `HeartbeatController` |
| `include/journal_and_recovery.hpp` | `OutboundJournal`, `InMemoryJournal`, `ReconciliationEngine` |
| `include/exchange_session.hpp` | `ExchangeSession` (top-level wiring) |
| `src/main.cpp` | 29 test assertions exercising every component individually and together |

## 8. How to talk through it in the interview

Open with the ownership model, then state the invariants:

> "I'll make the exchange session single-writer. Producers submit immutable
> order commands through a bounded MPSC ingress ring. The session thread
> owns order state, sequence allocation, protocol encoding, rate limiting,
> and the socket write path. This gives deterministic ordering and avoids
> locks around exchange state."

Invariants to state explicitly:

1. Every order command has a clear local acceptance/rejection outcome.
2. Only the session thread assigns outbound protocol sequence numbers.
3. Application commands are sent only when the session is `Active`.
4. Every accepted, unsent command is bounded, visible, and either
   transmitted, coalesced by a defined rule, rejected, or cancelled locally
   — never silently dropped without notifying the producer.
5. Order state changes are driven by explicit outbound commitment and
   inbound exchange events — not by socket `send()` returning successfully.
6. Exchange acknowledgements, not socket-write success, establish exchange
   acceptance.
7. Recovery can reconstruct enough state to avoid duplicate or lost orders.

That framing — architecture, correctness boundaries, and a clear low-latency
evolution path — is what a connectivity-team interview is testing for, more
than whether every class ends up fully lock-free by the end of the hour.
