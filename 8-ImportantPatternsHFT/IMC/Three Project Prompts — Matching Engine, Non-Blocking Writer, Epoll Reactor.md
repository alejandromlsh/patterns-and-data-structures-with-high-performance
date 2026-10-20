# Three Project Prompts for IMC Interview Preparation

Each prompt below is self-contained and meant to be pasted as the FIRST message of a
new thread. Do not paste more than one per thread: each is a full project.

Suggested order:
1. **Matching engine** first. It is a named interview segment with zero coverage in
   your existing projects, so it is your largest exposure.
2. **Non-blocking writer** second. It is small, and it closes the send-side hole in
   the outbound gateway you already have.
3. **Epoll reactor** third. It consumes the wake-up times that the scheduler and the
   writer already compute, so it makes most sense once both exist.

---

## SHARED CONTEXT BLOCK

Every prompt below already embeds this block. It is reproduced here on its own so you
can reuse it for any future project prompt.

> **Who I am and what this is for.** I am a C++ software engineer preparing for a
> two-hour design-and-implementation interview at IMC, a top-tier high-frequency
> trading market maker, for a position on the **connectivity team**. The interview is
> one hour of system design followed by one hour of live implementation. I work on
> Linux with GCC and C++20/23, CMake, and command-line tooling. I am advanced in
> modern C++, memory management, concurrency, and CPU-level performance work
> (cache behaviour, alignment, memory ordering, inspecting assembly), but some
> advanced topics are still being consolidated, so do not assume I have seen a
> specific technique before.
>
> **How I study, and what I need from you.** I learn by understanding architecture
> AND implementation together. I do not want a code dump I would have to
> reverse-engineer. Explain every component as a tutor would, assuming zero prior
> knowledge of that specific component, while never talking down to me about C++
> itself. Name every concept you use, explain why it exists, and explain what breaks
> without it. When you choose a data structure or an algorithm, state the
> alternatives you rejected and why. I want to be able to rebuild this from memory
> and defend every decision out loud, not recite it.
>
> **Quality bar.** Design quality and implementation quality must both be top tier -
> the standard is "an IMC engineer reading this would not wince". Integer arithmetic
> only for prices and quantities, never floating point. No allocation on hot paths.
> No exceptions on hot paths; use status codes or expected-style returns. Be explicit
> about thread ownership of every piece of mutable state.
>
> **Non-negotiable honesty rules.**
> - Do NOT declare a feature and then implement it as a silent no-op, a stub, an
>   empty function, or a "left as an exercise" comment. If a method, config field,
>   enum value, or data structure exists, something must actually read and use it,
>   and a test must prove it. I have been burned by this before: code that compiled
>   and passed tests while entire declared features were unreachable dead code.
> - Every claim about behaviour must be backed by a test that actually runs. Compile
>   and run everything you write, and report the real compiler output and the real
>   test pass/fail counts. Use `-std=c++20 -Wall -Wextra -Werror`.
> - Never state a latency or throughput number you have not measured. If you have not
>   benchmarked it, say so.
> - If you make a design choice that is wrong for production but right for an
>   interview (or vice versa), say which it is and why.
>
> **Text formatting constraint.** In source files, comments, and string literals, use
> ASCII only. No em-dashes, no smart quotes, no non-ASCII characters anywhere. This
> matters because those characters break my downstream tooling.
>
> **Deliverables I want, in this order.**
> 1. A **design document** covering the architecture: components, their single
>    responsibilities, the data path, thread ownership, and the state machines. This
>    is what I would narrate during the design hour.
> 2. A **full reference project**: headers plus sources, a CMakeLists.txt, and a real
>    test suite with a meaningful number of assertions, all compiling clean under
>    `-Wall -Wextra -Werror` and all passing.
> 3. An **evolution series** of numbered single-file steps
>    (`<Name>1.cpp`, `<Name>2.cpp`, ...) that build up from the simplest useful
>    version to the final one. Rules for these, which matter a lot to me:
>    - Each file is FULLY self-contained. Every enum, struct, type alias, and helper
>      from previous steps is reproduced in the file. I must be able to compile any
>      single step on its own with
>      `g++ -std=c++20 -Wall -Wextra -Werror -o stepN <Name>N.cpp` and run it.
>    - Each file has a runnable `main()` that demonstrates and ASSERTS the new
>      behaviour, printing pass/fail per assertion.
>    - Each file opens with a long header comment explaining: what problem this step
>      solves that the previous step could not, what I am learning in this step, what
>      new mechanism is introduced and why it is unavoidable, and what is deliberately
>      still missing.
>    - Each step must add ONE meaningful thing that requires real consideration. Do
>      not pad the series with trivial increments, and do not jump two ideas at once.
>    - If a later step makes an earlier step's simpler approach obsolete, explain
>      whether the earlier approach was WRONG or merely NARROWER. This distinction
>      matters to me: I want to be able to say "the simple version is correct at its
>      scope, and here is the scope change that forces the complex version".
> 4. An **interview triage table** classifying every component into exactly one of:
>    **implement live** (I must be able to type this from memory in 15 minutes),
>    **explain only** (I must be able to describe the mechanism precisely but should
>    not attempt to write it under time pressure), or **name only** (I only need to
>    know the term exists and roughly what problem it solves). Justify each placement
>    by expected time cost versus scoring value.
> 5. An **interviewer challenge section**. This is important and often omitted, so be
>    thorough. Cover: (a) the follow-up questions an HFT interviewer is most likely to
>    ask about each component, with model answers; (b) mid-implementation requirement
>    changes they may throw at me ("now make it support X", "what if two threads did
>    this", "what happens when this overflows") and how my design absorbs or fails to
>    absorb each one; (c) the deliberate simplifications in the reference
>    implementation that I should volunteer myself before being caught on them, since
>    naming your own limitations scores better than being cornered; (d) the traps
>    where the "obvious" answer is wrong.
> 6. A **mock exercise document**: a realistic problem statement as an interviewer
>    would give it, with a time-boxed minute-by-minute build plan for 45, 60, and 90
>    minute variants, so I can rehearse against the clock.
>
> Ask me clarifying questions first if any of the scope is ambiguous. Otherwise begin
> with the design document, and check in with me before generating the full evolution
> series so I can redirect the step boundaries if I disagree with them.

---

# PROMPT 1 - MATCHING ENGINE

Paste everything below into a new thread.

---

**[PASTE THE SHARED CONTEXT BLOCK ABOVE HERE, THEN CONTINUE WITH:]**

**The project: a limit order book matching engine.**

Build me a matching engine in modern C++ for a single instrument first, then show me
how it generalises to many. This is the exchange side: it receives inbound orders
from participants, decides which resting orders they trade against, emits executions,
and publishes the resulting book updates. It is explicitly NOT a market data feed
handler that reconstructs a book from reported events - I already have one of those,
and I want you to be precise about the difference, because the distinction (creating
trades versus observing them) is exactly the kind of scope boundary I should state
out loud in the interview before writing any code.

**Functional scope I want covered.**

- Limit orders resting on a book, with strict **price-time priority**: best price
  first, and FIFO within a price level.
- An aggressive order crossing the spread, sweeping multiple resting orders and
  multiple price levels, generating one execution per resting order it consumes, and
  resting any unfilled remainder.
- Cancel by order id.
- Amend / modify, and here I want the priority rules made explicit and tested: a
  quantity DECREASE retains time priority, while a price change or a quantity
  INCREASE loses it and goes to the back of the new level. Explain why real venues
  do this.
- Time in force: at minimum GTC, IOC, and FOK. FOK needs an all-or-nothing
  feasibility check BEFORE any mutation, which is a different code shape from IOC -
  make that contrast explicit.
- Market orders, and the protection they need against sweeping an entire thin book.
- Self-trade prevention: implement one policy, explain the alternatives
  (cancel-newest, cancel-oldest, cancel-both, decrement-and-cancel) and why a venue
  would choose each.

**Non-functional properties I want you to design for and explain.**

- **Determinism.** Identical input sequence must produce byte-identical output. Show
  me every place where non-determinism could leak in (hash-order iteration, wall
  clock, uninitialised memory, unordered container traversal) and how you excluded
  it. Explain why determinism is a regulatory and operational requirement for a
  venue, not just a nicety.
- **The data structure choice.** Compare, with real reasoning about cache behaviour
  and complexity: an ordered map of price levels; a flat array indexed by price tick
  with a bitmap of active levels so "find best bid" becomes one instruction; and a
  hybrid. State the memory cost and the bounded-tick-range assumption of the array
  version. Pick one for the reference implementation and justify it.
- **Order storage.** Intrusive doubly-linked list per price level for time priority,
  nodes drawn from a fixed-capacity pool, and an index from order id to node. Explain
  why indices beat pointers here.
- **Sequencing.** Every trade and book update carries a monotonic sequence number.
  Explain where in the mutation path the number is assigned and why it must be as
  late as possible, and what an allocated-but-unpublished sequence number costs a
  downstream consumer.
- **Side-effect ordering.** Whether trades are emitted before or after the book
  mutation is observable downstream. Pick an order and defend it.
- **Invariants and testing.** Give me a checkable invariant set (book never crossed,
  level quantity equals the sum of its orders, pool accounting balances, index and
  list agree) and a way to assert it after every operation in a debug build. I value
  invariant checking over a pile of example tests, so make this good.

**Specific mechanical traps I want handled and tested, not glossed over.**

- Iterator or reference invalidation when a sweep empties a price level and erases it
  while the loop is still walking.
- A resting order filled to exactly zero versus an aggressor with leftover quantity.
- An amend that targets an order which was filled a moment earlier.
- A cancel racing an incoming aggressive order in the same batch.
- Integer overflow on cumulative quantity or notional.
- The book becoming empty on one or both sides mid-sweep.

**Evolution series.** Build the steps so that each one forces a new idea. A shape I
would find useful, but propose your own if you think it teaches better: (1) one side,
one price, no matching, just resting and cancelling; (2) two sides plus a crossing
loop for a single price level; (3) multiple price levels and the ordered structure,
introducing the sweep; (4) time priority via the intrusive list plus the node pool,
i.e. the point where naive containers stop being adequate; (5) amend semantics and
time-in-force, which is where the priority rules bite; (6) self-trade prevention,
sequencing, and the invariant checker. Explain at each step whether the previous
step was wrong or merely narrower.

Finish with the triage table, the interviewer challenge section, and the timed mock
exercise, as described in the deliverables above.

---

# PROMPT 2 - NON-BLOCKING WRITER: PARTIAL WRITES AND EAGAIN

Paste everything below into a new thread.

---

**[PASTE THE SHARED CONTEXT BLOCK ABOVE HERE, THEN CONTINUE WITH:]**

**The project: a correct, low-latency, non-blocking TCP write path.**

Build me the send side of an exchange connection: the component that takes encoded
outbound messages and gets them onto a non-blocking TCP socket correctly, in order,
without ever putting a partial message on the wire, and without unbounded buffering.

I have an existing outbound order gateway whose transport writer is a stub, so this
is the hole I am closing. Treat this as a production-grade component, because for a
connectivity team this IS the job.

**Why I care, so you can aim the explanations.** I understand that `send()` on a
non-blocking socket can accept fewer bytes than offered or return -1 with
`EAGAIN`. What I want is to internalise the full set of consequences: who owns the
unsent remainder, how ordering is preserved, how framing survives a split, how
writability notification is armed and disarmed, and how this becomes the natural
backpressure signal for everything upstream.

**Functional scope.**

- Accept an encoded message and guarantee it reaches the socket in order, eventually,
  or that the caller is told it will not.
- Handle short writes by looping with an offset, and distinguish clearly between
  "made progress but not done", "made no progress, come back later", and "the
  connection is dead".
- Bounded pending buffer with an explicit policy when it fills. Explain why unbounded
  buffering is not an option: it converts a network slowdown into a memory blowup and
  a latency spiral, and it silently breaks the promise that a queued order is still
  relevant when it finally goes out.
- Expose the pending byte count and a high-water mark, because upstream components
  (a rate-limited scheduler, a risk gate) need this as a backpressure input.
- Expose whether writability notification should currently be armed.

**Correctness details I want covered, explained, and tested.**

- Short write is not an error. Loop with an offset over the remaining span.
- `EINTR` must be retried; `EAGAIN` / `EWOULDBLOCK` must not - explain the difference
  in meaning.
- `SIGPIPE`: why the default disposition kills the process on a peer close, and the
  two fixes (`MSG_NOSIGNAL` per call versus process-wide signal disposition) with
  tradeoffs.
- **Message atomicity over a byte stream.** TCP has no message boundaries, so a
  partial write can split a message. The invariant is that a second message must
  never begin on the wire before the first is fully out. Show me exactly which state
  enforces this.
- Gather writes with `writev` / `sendmsg` to avoid a copy when several small messages
  are pending, and the genuinely fiddly part: partial-write bookkeeping ACROSS
  iovecs, advancing into the middle of one entry.
- `TCP_NODELAY` and why Nagle plus delayed ACK is pathological for
  request-response-ish traffic. Also `SO_SNDBUF` sizing and what it actually controls.
- The low-latency policy question I most want a clear answer to: **try-write-first
  then arm on failure, versus always wait for a writability event.** Explain why the
  former is the right default for a latency-sensitive path (an idle socket usually
  accepts the write immediately, saving a full event-loop round trip) and what it
  costs (a syscall that sometimes fails, and slightly more complex state).
- Disarming writability when the buffer drains, and why leaving it armed on an idle
  writable socket is the classic 100%-CPU spin bug.
- Half-close, `shutdown` versus `close`, and draining pending data on a graceful
  shutdown versus dropping it on a fatal error.

**Testability.** I want this testable without a real socket. Design a seam - an
interface or a template parameter - so the syscall layer can be faked, and give me a
fake that can be scripted to accept exactly N bytes, to return `EAGAIN`, to return
`EINTR`, and to fail fatally, so every branch above has a deterministic test.
Explain the tradeoff between a virtual interface and a template parameter here, in
terms of both testability and the cost of an indirect call on a hot path. Then also
provide the real Linux implementation behind the same seam.

**Evolution series.** Suggested shape, but propose better if you can: (1) blocking
write, loop until done, so I see the baseline and why it cannot be used;
(2) non-blocking with a single pending message and an offset, introducing the state
machine; (3) a queue of pending messages plus the framing-atomicity invariant;
(4) bounded buffering with a backpressure signal and a rejection policy;
(5) `writev` gather writes with cross-iovec partial handling; (6) the full component
with arm/disarm signalling, error taxonomy, and the fake-syscall test suite.

Finish with the triage table, the interviewer challenge section, and the timed mock
exercise. For the challenge section, I especially want the answers to: "what if the
peer never reads?", "how do you know the message you sent is the message that got
there?", "what would you do differently for 10 sockets versus 10,000?", and "where
would kernel bypass change this design?"

---

# PROMPT 3 - EPOLL EVENT LOOP AND REACTOR

Paste everything below into a new thread.

---

**[PASTE THE SHARED CONTEXT BLOCK ABOVE HERE, THEN CONTINUE WITH:]**

**The project: a single-threaded epoll reactor for a trading connectivity process.**

Build me the event loop that owns the I/O for a trading gateway: one thread, many
file descriptors, a readiness-based dispatch to per-descriptor handlers, plus timer
integration.

**Why this specific project.** I have two existing components - a rate-limited
outbound scheduler and an exchange session - that each COMPUTE a next-wake-up time
and have no loop that consumes it. So they currently either busy-spin or depend on
someone calling them. The reactor is the piece that turns a computed wake-up time
into an actual `epoll_wait` timeout, which is what makes token-bucket throttling
cost nothing while waiting. I want you to treat "the loop consumes a
next-eligible-time from its handlers" as a first-class requirement, not an
afterthought.

**Functional scope.**

- Register, modify, and deregister a descriptor with an interest mask and a handler.
- A dispatch loop with a computed timeout, invoking readable / writable / error
  callbacks.
- Timer support. Compare two approaches and implement at least one properly:
  a `timerfd` registered as just another descriptor, versus a timer queue whose
  earliest deadline is folded into the `epoll_wait` timeout. State which is better
  for microsecond-scale scheduling and why.
- A clean way for a handler to say "I now have data to write, arm writability" and
  "I am drained, disarm it", since that is exactly what the non-blocking writer
  needs.
- Safe descriptor lifetime: a handler must be able to request its own removal and
  close from inside its own callback without a use-after-free.

**Design questions I want answered explicitly and not hand-waved.**

- **Level-triggered versus edge-triggered.** Full comparison. What ET buys, why it
  obliges you to drain until `EAGAIN`, exactly how an event is silently lost if you
  do not, and why LT is more forgiving but can spin if you fail to consume. Pick one
  for the reference implementation and defend it. This is the single most likely
  question I will be asked about this component, so make the answer excellent.
- **EPOLLONESHOT** and when it is the right tool.
- **Descriptor lifetime hazards.** Deleting a registration from inside its own
  handler; the fact that `close()` implicitly deregisters UNLESS the descriptor was
  duplicated, so an explicit `EPOLL_CTL_DEL` before close is the safe habit; and a
  deferred-destruction scheme so a handler can outlive the dispatch of its own event.
- **The events array.** It is fixed size, so a full array means there may be more
  ready descriptors. Explain the starvation risk and the fairness question, and
  whether to loop immediately or return to the caller.
- **Timeout computation.** -1 blocks forever and is only correct when genuinely
  nothing is pending; 0 is a poll and burns CPU. Show the correct derivation from the
  earliest pending deadline across all handlers, and handle the "already overdue"
  case.
- **Granularity.** `epoll_wait` takes a millisecond timeout, which is far too coarse
  for microsecond-scale rate-limit scheduling. Explain the options: `timerfd` with
  nanosecond resolution, a bounded spin when the next deadline is very near, or
  accepting the coarseness. Give me a defensible policy.
- `EINTR` from `epoll_wait`.
- **Low-latency alternatives, with honest tradeoffs.** Busy-polling and
  `SO_BUSY_POLL`; spinning on `recvmmsg` for a market data path; and kernel bypass
  as a concept. The tradeoff I want stated crisply: a spinning core buys
  sub-microsecond wake-ups and costs an entire core plus thermal and NUMA
  consequences, while epoll costs microseconds of wake-up latency and gives the core
  back. Say when each is correct.
- **Why single-threaded is a feature here.** Explain how single-threaded ownership of
  the loop is what allows every downstream component to be lock-free, and what you
  would have to add (and lose) to shard across threads: one epoll fd per thread
  versus a shared one, the thundering herd problem, `EPOLLEXCLUSIVE`, and how
  connection-to-thread affinity avoids cross-thread synchronisation entirely.

**Integration requirement.** Show me a worked end-to-end example: a listening socket
plus a connected session whose handler owns a non-blocking writer, driven by the
reactor, where a rate-limited scheduler's next-eligible-time becomes the loop's
timeout. It does not need to be a full gateway, but the wiring must be real and
runnable, so I can see how the pieces actually meet.

**Testability.** The loop must be testable deterministically. Consider a seam over
the syscalls, or use `socketpair` and `eventfd` to build real but fully controlled
descriptors in tests. Explain your choice.

**Evolution series.** Suggested shape: (1) a blocking single-socket loop, to show the
baseline and why it does not scale; (2) `poll()` over several descriptors, and why
its O(n) rescan per call is the thing epoll fixes; (3) minimal epoll with
level-triggered registration and a handler interface; (4) writability arming and
disarming driven by a pending write buffer; (5) timers and the computed timeout,
which is the step that kills the busy-spin; (6) edge-triggered with correct
drain-until-EAGAIN, plus safe deferred descriptor destruction. At each step say
whether the previous version was wrong or merely narrower.

Finish with the triage table, the interviewer challenge section, and the timed mock
exercise. For the challenge section I especially want model answers to: "walk me
through what happens from the packet arriving at the NIC to your handler running",
"how would you measure the latency this loop adds", "what happens under a
disconnect storm", and "how does this change if I tell you latency matters more than
CPU efficiency".
