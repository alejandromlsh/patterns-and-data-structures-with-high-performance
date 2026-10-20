# Outbound Exchange Gateway — Mock Interview Exercise

A self-run simulation of the 2-hour IMC connectivity-team format (1h design,
1h implement). Use a timer. Do not read ahead — the curveballs section is
deliberately placed at the end so you can't pre-plan around it.

Companion materials: `README.md` (design guide + tutor deep-dive),
`diagrams/` (architecture visuals), `include/` + `src/main.cpp` (reference
implementation — do not open these until after you finish, they are the
answer key).

---

## 0. Setup (2 minutes)

- Start a 120-minute timer, with a visible 60-minute checkpoint.
- Get a whiteboard, blank paper, or a drawing app — no code editor yet.
- Read the prompt below once. Do not re-read it during the design hour;
  in a real interview you won't get to either. Take your own notes.

---

## 1. The Prompt

*(Read this exactly as an interviewer would give it to you.)*

> "We'd like you to design a component that sits between our internal
> trading strategies and a single exchange order-entry connection. Multiple
> internal systems — market-making strategies, an OMS, sometimes a risk
> system — need to send new orders, cancels, and replaces to this one
> exchange session. The exchange requires strictly increasing sequence
> numbers on every outbound message, enforces per-message-type rate limits,
> and will drop the connection if we violate protocol rules. We also need to
> know reliably what happened to every order we sent, even across a
> disconnect and reconnect.
>
> Walk me through how you'd design this. We have about an hour for design,
> then we'd like you to implement the core of it."

You may ask clarifying questions. A real interviewer will answer some and
deflect others ("assume whatever's reasonable, tell me your assumption out
loud"). Below is a realistic Q&A — cover your own version before reading it.

<details>
<summary>Sample clarifying Q&A (open only after you've asked your own)</summary>

- **Q: What protocol — FIX, OUCH, something proprietary?**
  A: "Assume something FIX-like — sequenced, session-based. Don't worry
  about exact wire format, focus on the architecture around it."
- **Q: How many internal producer threads, roughly?**
  A: "Assume a small, fixed number — a handful, not thousands."
- **Q: Is this single-exchange or multi-exchange?**
  A: "Single exchange session for now. Mention how you'd extend it if you
  have time."
- **Q: What happens on disconnect — do we need to resend everything?**
  A: "You need to be able to reconcile state after reconnecting. You don't
  need to implement full recovery, but explain how you'd approach it."
- **Q: Do we need real persistence (disk) for the durability requirement?**
  A: "No — describe the interface and what you'd log, an in-memory
  stand-in is fine for the implementation."

</details>

---

## 2. Design Hour (60 minutes) — do this with pen/whiteboard only

Work through these in order. Suggested pacing in brackets — adjust based on
how the conversation would actually go, but don't let any single part eat
the whole hour.

1. **[5 min] State the ownership model first.** Before naming a single
   component, say out loud: who is allowed to touch what, from which
   thread? This is the highest-leverage sentence you can say in the whole
   interview — it's the answer to "why is anything designed the way it is."

2. **[10 min] Draw the boxes.** Producers → ingress queue → session owner
   thread → scheduler → encoder → transport → exchange, plus the inbound
   path. Don't label internals yet, just the big pipeline.

3. **[10 min] Name the concurrency boundary and defend your queue choice.**
   Where do multiple threads touch the same memory? What structure did you
   pick there, and why not a mutex + `std::queue`? This is where the
   SPSC-vs-MPSC conversation happens — have your answer ready (see
   `README.md` §9.2 if you want to re-check your own reasoning first).

4. **[10 min] Break down the scheduler.** What does "decide what to send
   next" actually require? Priority? Rate limits? What happens when a
   Replace arrives for an order that already has a pending Replace? What
   happens when the queue is full?

5. **[10 min] State the sequence-number invariant explicitly, unprompted.**
   Say: "I will not allocate an outbound sequence number until the instant
   I'm committing to transmit — not when it enters the queue." Explain why
   in one sentence (throttled/coalesced/rejected commands must not burn a
   sequence number). This single sentence is one of the most commonly
   checked correctness signals in this kind of interview.

6. **[10 min] Cover the inbound path and why it must exist.** A
   send-only design can't safely know order state, can't detect sequence
   gaps, and can't run heartbeats correctly. State what inbound messages
   feed which components (execution reports → order state; sequence gaps →
   recovery; any message → heartbeat liveness).

7. **[5 min] Name, don't design, the remaining pieces.** Durability/journal,
   reconciliation after reconnect, real transport partial-write handling —
   say what they're for and stop. Spending real design time here is a signal
   you're avoiding the harder decisions above.

**Self-check before moving to implementation:** did you say, out loud and
unprompted, all of: (a) single-owner-thread rationale, (b) your ingress
queue choice AND why not a mutex, (c) the sequence-allocation-at-commit
invariant, (d) why TCP-connected ≠ safe-to-trade? If you missed any of
these four, go back — they are worth more than any amount of extra detail
on the ones you did cover.

---

## 3. Implementation Hour (60 minutes) — now open an editor

Build in this exact order. Time-box each step; if you're stuck past your
budget, stub it with a comment and move on — finishing the vertical slice
matters more than perfecting any one piece.

| # | Time budget | Build |
|---|---|---|
| 1 | 5 min | Core types: order/client ids, `Side`, `CommandKind`, a `Priority` enum, an `OrderCommand` struct |
| 2 | 15 min | Your chosen ingress queue (N×SPSC fan-in, or MPSC if you're confident) — bounded, no allocation on the hot path |
| 3 | 10 min | `TokenBucket`: `tryAcquire`, `retryAfter`, integer/fixed-point math, injectable clock |
| 4 | 15 min | A scheduler: priority-ordered FIFOs, a `drain()` that stops at the first rate-blocked lane instead of skipping to lower priority |
| 5 | 10 min | An order state map with a `canSend()` legality check (reject a second cancel while one's in flight; reject actions on unknown orders) |
| 6 | 5 min | A trivial encoder (fixed-offset struct → bytes is fine) and a fake transport that records what it "sent" |

**Stretch goals only if all six are done with time left:** a session state
machine gating application traffic on "Active"; a heartbeat controller;
an in-memory journal that at least records what was sent.

**Explicitly do not attempt** (say this out loud instead of building it):
real FIX/binary wire encoding, real non-blocking socket I/O, disk-backed
journaling, full reconciliation after reconnect. Naming these correctly is
worth more than a half-finished attempt at building them.

---

## 4. Curveballs — read only after finishing steps 2 and 3

Answer each out loud, in one or two sentences, as if a real interviewer
just asked it mid-conversation. No re-reading the README first — this is
the test of whether the reasoning actually stuck, not whether you can look
it up.

1. Two strategy threads both submit a NewOrder for the same instrument at
   the same time. What in your design prevents them from corrupting shared
   state?
2. Your scheduler's rate policy says "not eligible yet" for the item at the
   front of the NewOrder lane. There's a Session-priority heartbeat message
   sitting in a lower-priority lane that's ready to go right now. Does it go
   out? Why or why not?
3. You send a Cancel for an order. Before you get a confirmation back, an
   execution report arrives saying the order fully filled. What should your
   order-state code do, and what would go wrong if it did the naive thing?
4. Where, exactly, in your pipeline is the outbound sequence number
   allocated, and what specifically breaks if you moved that allocation one
   step earlier?
5. The exchange sends you a message with sequence number 108, but you were
   expecting 105. What does your code detect, and what does it explicitly
   *not* decide on its own?
6. Your socket write call returns success. Can you now tell the trading
   strategy "your order was accepted by the exchange"? Why or why not?
7. You picked either a shared MPSC ring or N×SPSC rings for ingress. Defend
   why you didn't pick the other one, specifically for this problem's
   producer count.
8. A `Replace` for an order that hasn't been sent yet arrives, and there's
   already a pending (unsent) `Replace` for that same order sitting in the
   scheduler. What should happen to the queue, and why does the answer
   change if the original order had *already* gone out over the wire?
9. Why are `Priority` (Emergency/Cancel/Replace/NewOrder/Session) and
   `RateClass` (Session/Cancel/Replace/NewOrder/MassCancel) two separate
   concepts in this design instead of one enum?
10. If you had another 30 minutes, what's the single next thing you'd build,
    and why that one over the others still missing?

**Answer key location:** `README.md` §9 has the full reasoning for all ten
— check yourself against it, but write your own answer first for each.

---

## 5. Self-grading rubric

Score yourself honestly, 0–2 on each (0 = didn't cover, 1 = mentioned but
shaky, 2 = clear and correct):

- [ ] Single-owner-thread rationale stated unprompted
- [ ] Ingress concurrency boundary identified and queue choice defended
- [ ] Sequence-allocation-at-commit invariant stated unprompted
- [ ] Inbound path justified (not just "send" designed)
- [ ] Priority + rate-limit interaction correct (no priority inversion)
- [ ] Fill-vs-cancel race handled correctly
- [ ] Out-of-scope items named rather than attempted or ignored
- [ ] Implementation actually compiles/runs by the 60-minute mark
- [ ] At least 8/10 curveballs answered correctly without notes

24+ / 28: strong pass. 16–23: solid, revisit whichever rows scored 0–1.
Below 16: redo the design hour before your next mock — don't move on to
polishing implementation speed yet.
