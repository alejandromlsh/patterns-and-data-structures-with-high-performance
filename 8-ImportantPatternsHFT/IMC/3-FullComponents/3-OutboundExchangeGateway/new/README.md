# Outbound Exchange Gateway — IMC Design & Implementation Prep

This project is a compilable, tested vertical slice of an outbound exchange
gateway, built to match a 2-hour design-and-implement interview (1h design,
1h implementation) for a connectivity-team C++ role. Build it with:

```bash
g++ -std=c++20 -Wall -Wextra -Iinclude -o demo src/main.cpp && ./demo
```

or via CMake (`cmake -S . -B build && cmake --build build && ./build/demo`).

All 84 assertions in `src/main.cpp` pass under `-Wall -Wextra -Werror`. Every header can also be read and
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
| `src/main.cpp` | 84 test assertions exercising every component individually and together, including the coalescing rule table, terminal absorption, local cancel resolution and ingress rollback |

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
## 9. The tutor walkthrough — what every piece is and why it exists

This section assumes nothing. If a term appears for the first time, it is
defined right there. Read it in order — later sections build on earlier ones.

### 9.0 What is an "outbound exchange gateway", physically?

Picture the exchange as a company you can only talk to over one TCP socket
per trading session. That socket has rules: messages must arrive in a strict
numbered order (sequence numbers), you must prove you're alive every few
seconds (heartbeats), and if you say too much too fast they will kick you
off (rate limits) or reject your message. Every trading strategy, execution
algo, or risk system inside your firm that wants to buy or sell something
funnels its intent through **one piece of software that owns that socket**.
That piece of software is the outbound gateway. Its job is not "send bytes"
— its job is to be the single, correct, fast translator between "many
internal systems who want things" and "one strict external protocol that
must never be violated."

Two words explain almost every design decision in this codebase:
**correctness** (never violate the exchange's protocol rules, never lose
track of an order) and **latency** (the translation must add as few
nanoseconds as possible, because the firm's whole edge can be a few
microseconds of speed).

### 9.1 Why a single owner thread? (the idea everything else depends on)

Many parts of the firm — call them "producers" — want to send orders at the
same time: a market-making strategy thread, a risk-hedging thread, maybe a
manual trader UI. If each of those threads reached directly into shared
state (the order book of *your own outstanding orders*, the exchange
sequence counter, the socket) you would need locks (mutexes) everywhere
that state is touched, because two threads could otherwise:

- both think they're allowed to send order #1 (a lost decision),
- both grab sequence number 42 (a protocol violation — the exchange thinks
  you sent a duplicate or a gap),
- interleave partial writes to the socket (corrupted bytes on the wire).

Locks solve correctness but they cost latency: a mutex is (at best) tens of
nanoseconds of overhead, and worse under contention, plus it makes your
worst-case latency unpredictable (a thread can be paused while holding the
lock).

The fix used throughout this codebase — and throughout real trading
systems — is **single-writer ownership**: pick exactly one thread (call it
the *session thread* or *event loop thread*) that is the only thread
allowed to touch order state, sequence numbers, encoding, and the socket.
Every other thread is only allowed to *hand information to* that thread
through a queue. Inside the owner thread, there is no concurrency at all —
it's just normal single-threaded code, so **no locks are needed inside
`ExchangeSession`**. The only place concurrency (and therefore atomics/CAS)
is needed is at the queue boundary where multiple threads hand data to the
one owner thread. This is the "actor model" or "single-writer principle"
applied to a trading gateway, and it is the reason the whole system can
reason about correctness one thread at a time.

See diagram: `diagrams/01_overall_architecture.png`.

### 9.2 The ingress queue — and the real reason it's MPSC, explained slowly

You already understand this instinctively but let's make the reasoning
explicit and rigorous, the way you'd want to say it out loud in an
interview.

**What MPSC means, word by word:**
- **M**ulti — more than one.
- **P**roducer — a thread that pushes data *into* the queue.
- **S**ingle — exactly one.
- **C**onsumer — a thread that pops data *out of* the queue.

So an MPSC queue is a queue built for the specific shape "many threads write,
one thread reads." That shape is exactly what we have: Strategy thread A,
OMS thread B, Risk thread C (any number of producers) all want to call
`submit(OrderCommand)` at any time, and only the single session thread ever
calls `try_pop()`/drains the queue. So yes — your instinct is exactly right.
That's *why* we reach for something MPSC-shaped, structurally.

**But why can't we just reuse the SPSC ring you already know how to build,
with a mutex around it, for the "many producers" side?** You *could* — a
`mutex` + `SpscBoundedRing` would work correctness-wise (the mutex
serializes producers so only one at a time acts like "the" single
producer). The reason lock-free MPSC rings exist instead is the same
latency argument from 9.1: under a mutex, if producer A is holding the lock
and gets preempted by the OS scheduler (or just takes a cache miss) inside
the critical section, every other producer thread that wants to submit an
order stalls until A is scheduled again. That's an unbounded, unpredictable
tail latency — exactly what a trading system cannot tolerate. A **lock-free**
MPSC ring guarantees that no single thread's slowness or preemption can
permanently block another thread from making progress (specifically, this
implementation is *not* wait-free — a producer can retry — but no producer
can be blocked forever by another producer holding a lock, because there is
no lock to hold).

**Why can't we just use N independent SPSC rings (one per producer) instead
of one shared MPSC ring, since you already know SPSC cold?** You can, and
for a fixed, small number of producers this is a completely legitimate,
production-reasonable design — see 9.3 below, this is your fallback.

**The core mechanical difference between SPSC and MPSC, precisely:**

In your SPSC ring, there are two shared indices, `head_` (write position)
and `tail_` (read position). The producer thread is the *only* thread that
ever writes `head_`; the consumer thread is the *only* thread that ever
writes `tail_`. Each side only ever *reads* the other side's index (with
`memory_order_acquire`) to check "is there room?" / "is there data?". Because
exactly one thread can ever write to a given index, there is never a
question of "who gets to claim this slot" — there is only ever one
candidate. That is why your SPSC ring can be **lock-free and CAS-free**: a
plain atomic store with release semantics is enough to publish a write.

In an MPSC ring, multiple threads can call `try_push()` at literally the
same instant, and they might all compute "the next free slot is index 5."
Only one of them is allowed to actually claim slot 5 — if two threads both
wrote to slot 5, one write would silently overwrite the other, corrupting
data with no way to detect it. So the *producer side* needs a way to let
exactly one of several racing threads "win" a slot, and it needs the losers
to safely retry for the next slot instead. That's what
`compare_exchange_weak` (CAS = compare-and-swap) is for: each producer reads
the current write position, computes the slot it *thinks* it's claiming,
and atomically compares-and-swaps the shared counter from its old value to
old+1. If some other thread already advanced the counter, the CAS fails,
the thread reloads the (now newer) counter and tries again. Exactly one
thread's CAS can succeed for the same starting value, so exactly one thread
ends up owning any given slot — this is the "algorithm" part that SPSC
never needed.

The exact scheme implemented in this repo's `MpscBoundedRing` (in
`ring_buffer.hpp`) is a bounded MPMC ring restricted here to a single
consumer — the classic algorithm usually attributed to Dmitry Vyukov. Its
key extra idea beyond the CAS loop: **each cell carries its own
`sequence` atomic**, separate from the global counter. A producer that wins
a slot writes the payload *first*, then stores `sequence = slot + 1` with
`release` ordering — this is the "publish" step. The consumer only accepts a
cell once it observes (with `acquire`) that the cell's `sequence` matches
what it expects; this is what prevents the consumer from ever reading a
half-written cell, and it's also what lets producer B claim slot 5 again on
its *next* lap around the ring only after the consumer has already drained
slot 5's previous contents (the sequence check doubles as the "is this slot
actually free for reuse yet" check). See `diagrams/02_spsc_vs_mpsc.png` for
a side-by-side picture of exactly this difference.

**Direct answer to your question — do you need to be able to implement a
lock-free MPSC ring live, given you only know SPSC?**

Be honest with yourself about the actual ask: interviewers evaluating a
connectivity-team candidate in a 2-hour design+implement slot are testing
whether you can (a) correctly *identify* that the ingress boundary is a
many-producer/one-consumer problem and explain *why* that shape needs
something beyond a plain mutex, and (b) produce a correct, tested, bounded,
allocation-free implementation of *something* that solves it in the time you
have. They are much less likely to require you to derive Vyukov's exact
algorithm with all its sequence-number bookkeeping from scratch on a
whiteboard in real time — that's a genuinely hard piece of lock-free code
even for people who've written it before, and getting subtle memory-ordering
details wrong live is a bigger risk to you than a clean, simpler design.

So the pragmatic, honest plan:
1. **State the MPSC requirement out loud and correctly** — this is the part
   they're actually checking your judgment on, and you clearly already have
   it.
2. **Lead your implementation with N independent SPSC rings (one per known
   producer thread), with the session thread round-robin-polling all of
   them** — see `diagrams/03_ingress_topology_options.png`, Option B. This
   reuses *exactly* the lock-free algorithm you already have cold, it is a
   completely legitimate real-world design when the producer count is
   small and fixed (many real systems are built this way on purpose, not
   as a compromise), and it lets you spend your limited coding time on
   parts of the system that differentiate you more (state machine
   correctness, the scheduler, sequence-allocation timing).
3. **If you have time left over, or the interviewer explicitly asks for a
   single shared ingress point**, say you can sketch a bounded MPSC ring
   using a CAS loop plus a per-cell sequence number to publish safely (as
   described above), and offer to implement it if they want to see it —
   but don't let it become the thing that consumes your whole implementation
   hour if a simpler design is accepted.
4. Never reach for `std::mutex` + `std::queue` here without saying out loud
   *why* you're avoiding it (unbounded blocking, allocation per push,
   unpredictable tail latency) — even if time pressure forces you to fall
   back to it, naming the tradeoff explicitly is what shows judgment.

In short: knowing *why* MPSC is the right shape, and being able to defend a
correct simpler substitute (N×SPSC fan-in), covers the requirement. Being
able to derive full lock-free MPSC correctness from memory is a "nice extra
credit," not a hard gate — but it is a genuinely useful thing to practice
once, untimed, because the CAS-loop-plus-publish-sequence pattern reappears
in a lot of lock-free work.

### 9.3 `ExchangeSession` — the owner thread's home

This is not really "a component" in the sense of doing one job — it's the
container that *is* the single owner thread from 9.1. It holds one instance
of every other component listed below, and its methods (`onInbound`,
`onTimer`, and the private `drainIngress`/`scheduleOutbound`/`sendCommand`)
are the entire body of the event loop. `submit()` is the *only* method on
this class that's safe to call from another thread — it does nothing but
push into the ingress ring. Every other method assumes "I am the only
thread touching this object right now," which is what lets the rest of the
code below be written without a single mutex.

### 9.4 `OrderStateStore` — "is this legal, and what do I currently know?"

Think of this as *your firm's private ledger* of every order you've sent to
this exchange session — not the exchange's own book, not a firm-wide
accounting system, just "what do I, the gateway, currently believe is true
about each order I've touched." Two separate small enums avoid one giant
tangled enum:

- `ExchangeOrderStatus` — Unknown → Pending → Live → (PartiallyFilled) →
  Filled / Cancelled / Rejected / Expired. This is "what state is the order
  actually in."
- `PendingAction` — None / New / Replace / Cancel. This is "is there an
  in-flight request about this order that I haven't heard back on yet."

Keeping these separate means you can represent "the order is Live *and* I
have a Cancel in flight" without inventing a combined
`LiveWithCancelPending` enum value — and without that, you'd need one enum
value for every combination, which explodes combinatorially as you add more
states.

The single most important method is `canSend()` — it's the *legality gate*
that every outbound command must pass before it's even allowed onto the
scheduler: a brand-new order is only legal if that client order id has never
been seen; a Cancel/Replace requires the order to be known and not already
in a terminal state; and a second Cancel is refused while one Cancel is
already outstanding (you don't want to spam the exchange with duplicate
cancels for the same intent).

The other subtle thing worth understanding deeply: a **fill can race a
cancel confirmation**. You might send a Cancel, and before the exchange's
"cancel confirmed" message reaches you, the order actually filled a moment
earlier on the exchange's book and that fill message is also in flight to
you. If your code applied whichever message arrived second, a Filled order
could get incorrectly reverted to Cancelled. The code defends against this
explicitly with a single shared rule: `isTerminal(status)` is checked at
the top of *every* inbound handler (`onExchangeAck`, `onExchangeReject`,
`onExecution`, `onCancelConfirmed`). If the order has already reached any
terminal state - `Filled`, `Cancelled`, `Rejected` or `Expired` - the
handler increments `anomaly_count_` and returns without mutating anything.
This is called terminal absorption: the terminal, "money already changed
hands" state wins, and the refused message is *counted* rather than
silently discarded, so an operator can see that the exchange sent something
unexpected. Guarding only `== Filled` (an easy mistake) would still let a
late ack resurrect a Cancelled order.

### 9.5 `SessionStateMachine` — "am I even allowed to talk right now?"

This answers a *completely different* question from `OrderStateStore`:
not "is this specific order legal," but "is the connection itself in a
state where sending anything is safe at all." The states model the real
lifecycle of a session: `Disconnected → Connecting → TcpConnected →
LogonSent → Active`, plus `Recovering`, `LogoutSent`, `Closing`, `Failed`.

The single most important idea to say out loud in an interview: **a TCP
connection being open is not the same as being allowed to trade.** You can
have a perfectly healthy socket that hasn't logged on yet, or that's in the
middle of a sequence-gap recovery — sending a live order in that window
would violate the exchange's protocol. That's why there are two different
permission checks: `canSendApplicationTraffic()` is true only in `Active`
(real orders only go out when fully ready), while `canSendSessionTraffic()`
is true across a wider set of states (`TcpConnected`, `LogonSent`, `Active`,
`Recovering`, `LogoutSent`) because protocol housekeeping messages —
Heartbeat, Logon, Logout, ResendRequest — must keep flowing even while
you're not yet, or no longer, allowed to trade.

### 9.6 `SequenceNumberManager` — "which number is this message, and did I miss any?"

Most exchange protocols (FIX is the classic example) require every message
you send to carry a strictly increasing integer sequence number, and every
message you receive to carry the exchange's own strictly increasing
sequence number — two completely independent counters, one for your
outbound stream and one for the exchange's outbound (your inbound) stream.
This class holds exactly those two counters (`next_outbound`,
`next_expected_inbound`) and does two things with them: (1)
`allocateOutbound()` hands out the next outbound number, and (2)
`observeInbound(seq)` compares an incoming message's sequence to what it
expected and classifies the result as `InOrder`, `GapDetected` (you missed
a message — something needs to trigger recovery/resend logic), or
`DuplicateOrOld` (you already saw this one, ignore it).

**The single most important invariant in this entire codebase**, already
called out in the code comments and worth memorizing verbatim for the
interview: **never allocate an outbound sequence number until the instant
you are actually about to hand the encoded bytes to the transport.** If you
allocated a sequence number the moment a command *entered* the scheduler,
and that command later got rate-limited, coalesced away, or rejected before
actually being sent, you would have a sequence number that the exchange
will never see used — a permanent, unrecoverable gap from the exchange's
point of view, because the exchange has no way to know "42 was allocated
but intentionally never sent" versus "42 was lost on the wire." See
`diagrams/04_order_lifecycle_commit_point.png` for exactly where this
allocation happens in the pipeline, marked as the "COMMIT" step.

Also worth noting: this class only *detects* — `InOrder`/`GapDetected`/
`DuplicateOrOld` — it does not decide *what to do* about a gap. That policy
decision (trigger a resend request? tear down and reconnect? just log it?)
belongs to `SessionStateMachine` plus a recovery module, kept separate on
purpose so this class stays a small, easily-tested piece of pure counting
logic.

### 9.7 `OutboundScheduler` — the traffic controller

This is the busiest, most "systems-designy" component, so it's worth
breaking into its four sub-parts. Its overall job: given a pile of accepted
commands that all *want* to go out, decide which one is allowed to go out
*next*, right now, this instant — respecting priority, respecting rate
limits, and avoiding sending stale/superseded work.

**a) Priority lanes — `std::array<FixedFifo<PendingCommand,N>, 5>`.**
Rather than one big queue, there are five separate FIFOs, one per
`Priority` level (`Emergency=0, Cancel=1, Replace=2, NewOrder=3,
Session=4`). Why not a single `std::priority_queue`? Because the number of
priority levels is small, fixed, and known ahead of time — an array of
plain FIFOs gives you FIFO-fairness *within* a priority level (first Cancel
in is the first Cancel out) for free, has predictable O(1) push/pop with no
tree rebalancing, and — critically — lets you efficiently *update or remove*
a specific pending item later (needed for coalescing), which
`std::priority_queue` does not support without extra bookkeeping.
`drain()` scans priority levels **in order starting from 0 (Emergency
first)** and only moves to a lower-priority lane once the current one is
either empty or blocked by the rate policy — and if the head of a lane is
rate-blocked, `drain()` **stops entirely** rather than letting a lower
priority "jump the queue," because letting Session-priority traffic sneak
ahead of a blocked NewOrder would violate the whole point of having
priorities.

**b) `HierarchicalRatePolicy` (built on `TokenBucket`) — "am I actually
allowed to send this, right now, given every rate limit that applies?"**
A `TokenBucket` holds a capacity and a refill rate; `tryAcquire(cost)`
succeeds only if there are enough "tokens" available, and consumes them if
so. `HierarchicalRatePolicy` composes *several* buckets at once — one
session-wide bucket, one bucket per `RateClass` (Session / Cancel / Replace
/ NewOrder / MassCancel — deliberately a *different* concept from
`Priority`, because an exchange throttles message *types*, independent of
how urgently *you* consider them), and optionally a per-instrument bucket
for new orders. The subtle correctness point: `tryAcquire()` does a
**two-phase, all-or-nothing check** — it first asks every applicable bucket
"would you allow this?" (via `retryAfter() == 0`) *before* debiting any of
them, and only commits (actually deducts) from all of them if every single
one said yes. Without this, you could debit the session-wide bucket and
then discover the per-instrument bucket says no — leaving you having "spent"
budget on a message you never actually sent.

**c) `CoalescingIndex` — "is there already a pending version of this order I
should update instead of stacking on top of?"** Maps a client order id to
the location (priority lane + slot + a "generation" counter used to detect
stale handles) of its most recent *not-yet-sent* pending command. The rule
table it encodes: a new Replace should overwrite an already-pending
Replace for the same order (only the latest modification matters); a Cancel
against an order whose NewOrder hasn't been sent yet can just drop both
locally (nothing to cancel on the exchange, since the exchange never saw
the order); but once a NewOrder has actually left the wire, a later Cancel
can never be "coalesced away" — it must actually be sent, because only the
exchange's book can be told to remove a resting order. This full rule table is implemented in
`OutboundScheduler::enqueue()`: `locate()` looks the order up in the
`CoalescingIndex`, validates the handle (right generation, not tombstoned,
same client order id) and returns a mutable reference to the queued slot,
which is then either overwritten in place, tombstoned, or refused. The
handle validation matters because a `FixedFifo` slot can be reused by a
different order after a pop, so a stale handle must never be allowed to
overwrite an unrelated command - see the SLOT/GENERATION INVARIANT comment
at the top of `outbound_scheduler.hpp`.

**d) `BackpressurePolicy` — "the scheduler itself is filling up, now what?"**
When a lane approaches its capacity, someone has to decide what happens to
new commands. The policy distinguishes by command type and available
headroom: Cancel/MassCancel get a reserved slice of capacity and, if even
that's exhausted, `EscalateRisk` (this is serious — you couldn't even
cancel, which is the worst failure mode for a trading system); Replace
prefers `Coalesce` when full (better to merge than to reject a
modification); NewOrder simply gets `RejectUpstream` when full (tell the
originating strategy "no," rather than silently dropping it); Session
traffic (heartbeats etc.) is always `Accept` since it's tiny and vital.

### 9.8 `MessageEncoder` — the only place that knows the wire format

A deliberately "dumb," pure function: given a domain command plus an
already-allocated sequence number and timestamp, produce the exact bytes
the exchange expects. It must know nothing about priority, rate limits,
sequence *allocation* (it receives the number, it doesn't create it), order
state, or sockets — that isolation is the whole point, because it means
swapping exchanges/protocols (FIX vs a proprietary binary protocol vs OUCH)
only ever touches this one class. This repo's encoder uses a toy fixed-offset
binary layout (`[seq:8][kind:1][client_order_id:8][instrument_id:4]
[side:1][price:8][qty:8]`, written with `memcpy` into a fixed 128-byte
buffer — no heap allocation) purely so the pipeline is end-to-end testable
without a real protocol spec. A real FIX encoder would instead build the
standard header (`BeginString`/`BodyLength`/`MsgType`/`MsgSeqNum`/
`SendingTime`), serialize `tag=value` pairs separated by the SOH control
character, and append a checksum trailer
([FIX message mechanics](https://medium.com/@farjad.ajfa.khan0/the-backbone-of-the-electronic-financial-system-fix-bd79d5280aa7)).

### 9.9 `ITransportWriter` / `FakeTransportWriter` — the socket boundary, abstracted

An interface with three operations: `enqueue` (accept bytes to send),
`flush` (attempt to actually write pending bytes to the OS), `writable`
(can I write more right now, or is the socket backed up). Abstracting this
behind an interface means the rest of the system — scheduler, sequence
manager, encoder — never needs to know or care whether it's talking to a
real kernel socket, a DPDK-based user-space networking stack, or (as in
this repo) a `FakeTransportWriter` that just stores every "sent" message in
a vector, which is what makes the other 90% of the system unit-testable
without a real network. There's also an uncompiled `TcpTransportWriterSketch`
in the codebase, included only to *show the shape* of what a real
non-blocking TCP writer needs to handle: partial writes (the OS may accept
fewer bytes than you asked it to write), a bounded internal byte queue for
the unwritten remainder, and a `write_blocked_` flag so the event loop knows
to wait for the socket to become writable again instead of busy-spinning or
blocking.

### 9.10 `HeartbeatController` — proving you're still alive, and checking the exchange is too

Most exchange session protocols require both sides to prove liveness
periodically even when there's no real trading traffic — otherwise a
silently-dead TCP connection (common on real networks — cables get
unplugged, NAT boxes drop idle connections) could go undetected for a long
time. The controller's `poll()` implements the standard FIX-style pattern:
if nothing has been heard from the exchange for longer than the heartbeat
interval and there isn't already an outstanding "prove you're alive"
request, send a `TestRequest`; if a `TestRequest` is already outstanding
and *still* nothing has arrived, declare a timeout (the connection is
considered dead — this is what should trigger `SessionStateMachine` into
recovery/disconnect handling); otherwise, if it's simply been a while since
*you* last sent anything outbound, send a plain `Heartbeat` so the exchange
doesn't suspect *you're* dead. Any inbound message at all resets the
"waiting for a response" flag, since it proves the connection is alive
regardless of what the message actually was.

### 9.11 `OutboundJournal` / `ReconciliationEngine` — "what actually happened, and how do I recover?"

The core problem these exist to solve: **a successful socket write proves
nothing about whether the exchange actually received or acted on your
message.** After a disconnect, any given outbound message you sent has one
of (at least) four possible fates from the exchange's point of view: it
never arrived at all; it arrived at the OS/network layer but never reached
exchange application logic; it reached the exchange and was processed but
the acknowledgement was lost on the way back to you; or it was fully
processed (possibly even filled) before you reconnect and you simply
haven't heard about it yet. Without a durable record of what you *tried* to
send and when, you have no way to distinguish these cases after a
reconnect, which means you can't safely decide "should I resend this or
not" (resending a NewOrder that already filled could create a duplicate
position).

`OutboundJournal` is the interface for durably recording outbound (and
inbound) messages and persisting sequence state — `appendOutbound`,
`appendInbound`, `persistSequence`, `flush`. `InMemoryJournal` (the concrete
class actually worth building in a 2-hour interview) is exactly what it
sounds like — a durable-*shaped* API backed by an in-memory container, which
lets you demonstrate the interface and the call sites are correct without
spending your limited time on real file I/O, fsync policy, or log rotation.
`ReconciliationEngine` is included only as an uncompiled sketch — it
represents the *post-reconnect* step of comparing your journal's view of
"what I last knew" against a fresh snapshot the exchange gives you (e.g. via
a mass status request) and reconciling any differences. Know its *purpose*
and be ready to describe it in a sentence or two; you are not expected to
build it live.

### 9.12 `TokenBucket` — the primitive underneath the rate policy

Worth calling out on its own because of one detail: `Credits` is a
`uint64_t` **fixed-point** integer, not a floating-point number. Rate
limiting via floating point accumulates tiny rounding errors every refill
tick, which over millions of ticks in a long-running trading session can
drift into either over- or under-throttling — a correctness bug that would
be maddening to diagnose in production. Fixed-point integer math avoids
that entirely. It's also worth noting `refill()` uses a `__int128`
intermediate value internally — refill math multiplies a time delta by a
rate, and doing that multiplication in a plain 64-bit integer can silently
overflow for large deltas/rates; widening to 128 bits before narrowing back
down avoids that. `tryAcquire(cost, now)` mutates the bucket's state (it
actually spends tokens); `retryAfter(cost, now)` is a `const`,
non-mutating *projection* — "if I asked at this same `now`, when would this
succeed" — which is what lets `nextEligibleTime()` in the scheduler ask
"when will the head of this lane become sendable" without accidentally
spending any tokens just by checking.

---

## 10. Must-implement-live vs. must-know-the-name

Use this table to budget your 1-hour implementation window. "Implement"
means: be ready to write working, tested code for this, unprompted.
"Know the name & purpose" means: you should be able to explain what it is
and why it exists in one or two sentences, and sketch its shape on request,
but building the full thing live is not a reasonable expectation in a
2-hour slot.

| Component | Expectation | Why |
|---|---|---|
| `OrderCommand` + ids/enums (`types.hpp`, `order_command.hpp`) | **Implement** | Trivial but everything else depends on it; skipping it stalls the whole session |
| Ingress queue: N×`SpscBoundedRing` fan-in (Option B) | **Implement** | Reuses your existing SPSC skill; correct, bounded, lock-free, defensible design |
| Ingress queue: lock-free `MpscBoundedRing` (Vyukov-style, Option A) | **Know the shape; implement only if time allows / explicitly asked** | Correct CAS-loop-plus-publish-sequence lock-free MPSC is genuinely hard to get exactly right live; the N×SPSC fallback is an accepted substitute |
| `TokenBucket` | **Implement** | Small, self-contained, directly testable, shows numerics judgment (fixed-point, overflow-safe refill) |
| `OutboundScheduler` priority lanes (array of FIFOs) | **Implement** | This is the centerpiece "systems design" component interviewers most want to see coded |
| `HierarchicalRatePolicy` (at least session + one per-class bucket) | **Implement (can simplify to 1–2 levels)** | Shows you understand composed/two-phase rate checks; full instrument-level granularity is a stretch goal |
| `CoalescingIndex` (data structure + rule table) | **Know the rules; implement lookup structure if time allows** | State the rule table first, it is cheap and scores well. The in-place overwrite wiring (handle validation against slot reuse) is the genuinely hard part; implement it only if the lanes are already working |
| `BackpressurePolicy` (decide-by-type logic) | **Implement (can be a simple switch)** | Cheap to build, demonstrates you thought about "queue is full, now what" per message type |
| `OrderStateStore` + `canSend()` legality gate | **Implement** | This is the correctness core of the whole gateway; interviewers will probe edge cases here (fill-vs-cancel race) |
| `SessionStateMachine` (states + transitions) | **Implement (can trim to Disconnected/Connecting/Active/Recovering/Failed)** | Core lifecycle judgment; full FIX state set is a stretch goal, the *concept* is what's graded |
| `SequenceNumberManager` | **Implement** | Small, and the "allocate at commit time, not enqueue time" invariant is a very commonly probed trap |
| `MessageEncoder` (toy fixed-offset layout) | **Implement a stub version**; **know the real FIX/OUCH structure by name** | You need *a* working encode step for the pipeline to be end-to-end testable; real protocol encoding is out of scope |
| `ITransportWriter` interface + `FakeTransportWriter` | **Implement** | Needed to make everything testable without a real socket; trivial once the interface shape is right |
| Real non-blocking TCP writer (partial writes, `write_blocked_`) | **Know the shape only** | epoll/non-blocking I/O correctness is a large topic on its own; describing partial-write handling verbally is sufficient |
| `HeartbeatController` | **Implement (can be a simplified 2-state version)** | Small state machine, shows protocol-liveness awareness, cheap to build |
| `OutboundJournal` / `InMemoryJournal` | **Implement the interface + in-memory backing** | Cheap to build, demonstrates you understand durability *as a concept* without needing real file I/O |
| Real durable/fsync journal strategy | **Know the name & tradeoffs only** | Disk durability strategy is its own deep topic; say the words "write-ahead log," "fsync policy," "group commit" and move on |
| `ReconciliationEngine` | **Know the purpose only** | Explicitly a sketch in this codebase; describe post-reconnect reconciliation verbally |
| Multi-session / multi-exchange routing | **Know the name only** | Out of scope for a single 2-hour connectivity-role slot; mention it exists as a natural evolution |

---

## 11. Reading the diagrams

Four diagrams accompany this guide, each answering a different question:

1. **`diagrams/01_overall_architecture.png`** — the full picture: which
   thread owns which box, and the exact call sequence for one order
   (`submit()` → `canSend()`/`onAcceptedLocally()` → `enqueue()` → priority
   lane → `tryAcquire()` → `allocateOutbound()` → `appendOutbound()` →
   transport → exchange), plus the inbound feedback path at the bottom
   (exchange → socket reader → `SpscBoundedRing<InboundEvent>` →
   `onInbound()` → `SequenceNumberManager`/`SessionStateMachine`/
   `OrderStateStore`).
2. **`diagrams/02_spsc_vs_mpsc.png`** — the actual mechanical difference
   between your existing SPSC skill and the MPSC problem: SPSC has exactly
   one writer per index (no race, no CAS needed); MPSC has multiple threads
   racing for the same slot (needs a CAS loop plus a per-cell publish
   sequence so the consumer never reads a half-written cell).
3. **`diagrams/03_ingress_topology_options.png`** — the two legitimate ways
   to build the ingress boundary: Option A (one shared lock-free MPSC ring)
   vs. Option B (N independent SPSC rings + round-robin polling by the
   session thread) — and the honest tradeoffs of each, so you can defend
   whichever you build.
4. **`diagrams/04_order_lifecycle_commit_point.png`** — the single most
   commonly probed correctness trap in this whole design: exactly where in
   the pipeline the outbound sequence number gets allocated (only at the
   `COMMIT` step — after legality, priority, and rate checks have already
   passed), and why every stage before that point can still drop, reject,
   throttle, or coalesce the command away for free, with no sequence gap
   created.
