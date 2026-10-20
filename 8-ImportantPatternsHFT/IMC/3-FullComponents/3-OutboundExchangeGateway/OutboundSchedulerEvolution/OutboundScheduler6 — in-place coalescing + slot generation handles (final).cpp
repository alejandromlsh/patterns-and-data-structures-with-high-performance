// =============================================================================
// STEP 6 - THE PRODUCTION SCHEDULER: IN-PLACE COALESCING ACROSS LANES
// =============================================================================
//
// Step 5 already had working coalescing. This step is NOT a bug fix. It is a
// SCOPE WIDENING, and the whole point of the step is that widening the scope
// forces three new mechanisms into existence that were genuinely unnecessary
// before. That is the interesting engineering content here, and it is exactly
// the kind of "why did you need that" question an interviewer drills into.
//
// WHAT STEP 5 DID, AND WHY IT WAS ALREADY CORRECT
//   Step 5 indexed ONLY Replace commands, and every Replace lives in ONE lane
//   (Priority::Replace). When a newer Replace arrived it walked that single
//   lane, flipped the old entry's `cancelled` flag, pushed the new Replace at
//   the BACK, and repointed the index. On send it called
//   coalescing_.erase(id) unconditionally.
//
//   That unconditional erase was safe in step 5, and it is important that you
//   understand WHY, because otherwise this step looks like a correction:
//   with only one indexed kind in only one lane, the index can never point at
//   an entry sitting in a lane you are not currently draining. There is no
//   second lane for a stale entry to hide in. The invariant held for free.
//
// WHAT STEP 6 CHANGES (the "jump")
//   1. ALL command kinds get indexed, not just Replace.
//   2. Which means the index now spans FIVE lanes, not one.
//   3. Which means coalescing must reach into the MIDDLE of a lane and
//      overwrite an element in place, rather than tombstone-and-repush.
//
//   Each of those three forces new machinery. Below, in order.
//
// -----------------------------------------------------------------------------
// NEW MECHANISM 1: IN-PLACE OVERWRITE (and why tombstone-and-repush is worse)
// -----------------------------------------------------------------------------
// Step 5's Replace coalescing tombstoned the old entry and pushed the new one
// at the BACK of the lane. Two things are wrong with that once you care about
// latency and fairness:
//
//   a) THE QUEUE GROWS. The tombstone still occupies a slot until drain()
//      reaches it. Under sustained amendment pressure - a market maker
//      repricing the same order hundreds of times per second while the
//      Replace lane is throttled - you accumulate one dead slot per
//      amendment. A 64-slot lane full of tombstones for a single order will
//      reject a Replace for a DIFFERENT order with RejectedQueueFull. The
//      lane's capacity is being consumed by garbage.
//
//   b) FIFO POSITION IS LOST. The order had earned its place in the queue.
//      Repricing it should not send it to the back of the line behind orders
//      that arrived later. Step 5 silently penalises the most actively
//      managed orders, which are usually the ones that matter most.
//
// In-place overwrite fixes both: `pending->command = std::move(command)`. The
// slot count does not change, and the position in the FIFO is retained. The
// cost is that you now need a way to *reach* that middle element, which is
// mechanism 2.
//
// -----------------------------------------------------------------------------
// NEW MECHANISM 2: PHYSICAL SLOTS + at_slot() (and why not an iterator)
// -----------------------------------------------------------------------------
// To overwrite a middle element you need a handle to it. Three options:
//
//   * A pointer or reference. Unsafe: FixedFifo owns a std::array, and while
//     the array never reallocates, a raw pointer tells you nothing about
//     whether the element it points at is still the element you meant. It
//     would silently alias whatever got pushed there next.
//   * Walk the lane every time (step 5's for_each_mutable). Correct, but
//     O(lane size) per enqueue. On a 4096-slot lane in the enqueue hot path
//     that is unacceptable: you have turned an O(1) operation into a scan.
//   * Record the PHYSICAL BUFFER SLOT. O(1) to store, O(1) to resolve. This
//     is what the project does, and it is why FixedFifo grows at_slot() and
//     back_slot() in this step.
//
// The slot is a raw index into the underlying std::array. It is stable for
// the lifetime of the element, because push_back and push_front only move
// head_ and count_ - they never relocate an existing element. Crucially,
// pop_front followed by push_front of that same element returns it to the
// SAME slot, which is what makes a throttled requeue safe: the index handle
// recorded before the failed drain is still valid afterwards.
//
// But a slot is meaningless after its element is popped, and may be REUSED by
// a later push. A bare slot is therefore not a safe handle. Hence mechanism 3.
//
// -----------------------------------------------------------------------------
// NEW MECHANISM 3: THE GENERATION GUARD (the subtle one - understand this)
// -----------------------------------------------------------------------------
// Every pushed command gets a monotonically increasing `generation`. The index
// stores {priority, slot, generation}. Two separate guards use it:
//
//   locate(id) - before trusting a handle, re-verify FOUR things:
//       the slot is in range, the element's generation matches the handle's,
//       the element is not tombstoned, and the element's client order id
//       really is the one we looked up. Any mismatch means the slot was
//       reused or the entry died, so the handle is stale and we treat the
//       order as having no pending command. Without the generation check you
//       would overwrite an unrelated order's command with this one - a
//       catastrophic, near-undebuggable bug: you would send order B's
//       payload under order A's identity.
//
//   eraseIndexIfPointsTo(id, generation) - on every path that removes an
//       element (sent, or drained-as-tombstone), erase the index entry ONLY
//       IF it still names that exact generation. This is the guard step 5 did
//       not need. Now that the index spans lanes, the entry for order X may
//       name a generation living in a DIFFERENT lane than the one you are
//       draining. Unconditional erase would then delete a live, needed entry.
//       main() demo 8 below constructs exactly that case and shows the
//       concrete damage: a Cancel would get transmitted for an order the
//       exchange has never seen.
//
//   A detail worth being able to state: FixedFifo::pop_front moves the
//   element out member-wise, so a moved-from slot still holds its old
//   generation value. The moved-from state is not a poison value you can
//   test. That is precisely why correctness must come from the index side
//   (erase on every removal path) rather than from inspecting the slot.
//
// -----------------------------------------------------------------------------
// NEW: THE FULL COALESCING RULE TABLE (step 5 had only the first row)
// -----------------------------------------------------------------------------
//   incoming   | already queued unsent | action                         | result
//   -----------+-----------------------+--------------------------------+----------------
//   Replace    | Replace               | overwrite in place, bump gen   | Coalesced
//   Cancel     | Replace               | tombstone Replace, queue Cancel| Accepted
//   Cancel     | NewOrder              | annihilate BOTH, send nothing  | ResolvedLocally
//   Replace    | Cancel                | refuse                         | RejectedInvalidState
//
// Row 3 is the highest-value row and the one to lead with in an interview,
// because it is a pure latency and cost win with no downside: if the NewOrder
// never reached the wire, the exchange has no idea the order exists, so there
// is nothing to cancel. You send ZERO messages, spend ZERO rate budget, and
// avoid a full round trip. The caller has one obligation, which is why this
// needs its own return value rather than being invisible: it MUST forget the
// order in OrderStateStore, because no exchange reply will ever arrive to
// resolve that record. Silently returning Accepted would leak a Pending
// record forever and permanently burn that client order id.
//
// Row 4 is where you show judgement rather than mechanism. Amending an order
// you have already decided to pull is not a coherent intent, and racing your
// own two commands is worse than refusing one. Refuse, and let the caller
// decide.
//
// Note a deliberate hole in the table, and be ready to name it: NewOrder
// arriving behind an unsent Cancel for the same id is NOT handled, and falls
// through to a normal push. That interleaving is reachable, because the real
// ingress is a multi-producer ring, so two strategy threads can enqueue out
// of intended order. The right fix is upstream - client order ids should not
// be reused - and saying "I know this is unhandled and here is why I would
// fix it upstream instead" scores better than pretending the table is total.
//
// -----------------------------------------------------------------------------
// ALSO NEW IN THIS STEP (smaller, but they are real gaps if left out)
// -----------------------------------------------------------------------------
//   * cancelPendingFor(id) - walks ALL lanes and tombstones every unsent
//     command for one order. Needed because the caller (ExchangeSession) may
//     learn from OrderStateStore that an order never reached the wire, and
//     must then kill whatever is still queued for it anywhere. A single-lane
//     scan cannot do this once the index spans lanes.
//   * Config::per_priority_capacity enforced as a RUNTIME soft cap, separate
//     from kLaneStorage, the COMPILE-TIME storage bound. Why two numbers:
//     the array size must be a constant, but an operator needs to tune the
//     admission threshold without a recompile. The constructor clamps, so the
//     runtime value can only ever lower the bound, never overflow the array.
//   * Config::reject_new_orders_when_congested - lets an operator choose
//     best-effort admission over fast rejection. A config flag that nothing
//     reads is a lie in your design document, so it reads it.
//   * A five-valued BackpressureAction (Accept, Coalesce, RejectUpstream,
//     DropLocally, EscalateRisk) with every value mapped to a concrete
//     EnqueueResult. Note Coalesce reached HERE means "congested and there
//     was nothing to coalesce against" (a real coalescing target would have
//     returned earlier), so it maps to RejectedQueueFull rather than
//     pretending to coalesce.
//
// -----------------------------------------------------------------------------
// INTERVIEW TRIAGE FOR THIS STEP SPECIFICALLY
// -----------------------------------------------------------------------------
//   MUST be able to implement live:
//     - the rule table as a switch or if-chain (state it out loud first, it
//       is cheap and scores immediately)
//     - tombstone-on-supersede plus skip-tombstones-in-drain, i.e. step 5's
//       simpler model. This is the version to write on a whiteboard.
//   MUST be able to EXPLAIN but should only implement if the lanes already
//   work and you have time left:
//     - slot + generation handles and the two guards. Say the sentence "a
//       popped slot can be reused, so the handle needs a generation to
//       detect it" and you have already banked most of the credit.
//   ONLY need to know the name:
//     - hazard pointers or epoch reclamation, i.e. what you would need
//       INSTEAD of generations if the queue were lock-free and multiple
//       threads could pop concurrently. Here the scheduler is owned by one
//       thread, so a plain counter suffices - and saying that you know the
//       single-threaded ownership is what buys you the cheap solution is the
//       strongest version of this answer.
//
// COMPILE & RUN:
//   g++ -std=c++20 -Wall -Wextra -Werror -o step6 OutboundScheduler6.cpp && ./step6
// =============================================================================

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <optional>
#include <unordered_map>

// =============================================================================
// PART 1 - unchanged from steps 1 through 5, reproduced so this file is
// self-contained. Skim it if you already know it; nothing here is new.
// =============================================================================

using Clock     = std::chrono::steady_clock;
using TimePoint = Clock::time_point;
using Credits   = std::uint64_t;

class TokenBucket {
 public:
  TokenBucket() noexcept : TokenBucket(1, 1, TimePoint{}) {}
  TokenBucket(Credits capacity, Credits refill_per_second, TimePoint now) noexcept
      : capacity_(capacity), available_(capacity), refill_per_second_(refill_per_second), last_refill_(now) {}

  [[nodiscard]] bool tryAcquire(Credits cost, TimePoint now) noexcept {
    refill(now);
    if (available_ < cost) return false;
    available_ -= cost;
    return true;
  }

  [[nodiscard]] std::chrono::nanoseconds retryAfter(Credits cost, TimePoint now) const noexcept {
    Credits available = available_;
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(now - last_refill_);
    const Credits projected = static_cast<Credits>(
        (elapsed.count() > 0) ? (static_cast<__int128>(elapsed.count()) * refill_per_second_) / 1'000'000'000LL : 0);
    available = std::min(capacity_, available + projected);
    if (available >= cost) return std::chrono::nanoseconds{0};
    const Credits deficit = cost - available;
    if (refill_per_second_ == 0) return std::chrono::nanoseconds::max();
    const auto nanos = (static_cast<__int128>(deficit) * 1'000'000'000LL) / refill_per_second_;
    return std::chrono::nanoseconds{static_cast<std::int64_t>(nanos)};
  }

  void refill(TimePoint now) noexcept {
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(now - last_refill_);
    if (elapsed.count() <= 0) return;
    const Credits gained = static_cast<Credits>(
        (static_cast<__int128>(elapsed.count()) * refill_per_second_) / 1'000'000'000LL);
    if (gained > 0) {
      available_ = std::min(capacity_, available_ + gained);
      last_refill_ = now;
    }
  }

 private:
  Credits capacity_, available_, refill_per_second_;
  TimePoint last_refill_;
};

using ClientOrderId = std::uint64_t;
using InstrumentId  = std::uint32_t;

enum class CommandKind : std::uint8_t { NewOrder, Cancel, Replace, MassCancel, Heartbeat };
enum class Priority : std::uint8_t { Emergency = 0, Cancel = 1, Replace = 2, NewOrder = 3, Session = 4, Count };
[[nodiscard]] constexpr std::size_t toIndex(Priority p) noexcept { return static_cast<std::size_t>(p); }
enum class RateClass : std::uint8_t { Session, Cancel, Replace, NewOrder, MassCancel, Count };
[[nodiscard]] constexpr std::size_t toIndex(RateClass c) noexcept { return static_cast<std::size_t>(c); }

struct OrderCommand {
  CommandKind kind{CommandKind::NewOrder};
  Priority priority{Priority::NewOrder};
  ClientOrderId client_order_id{0};
  InstrumentId instrument_id{0};
  double replace_price{0.0};  // only meaningful for Replace; shows WHICH replace won

  // NEW IN STEP 6 (small but load-bearing): not every command names a single
  // order. A MassCancel targets a whole instrument or the entire session, and
  // a Heartbeat targets nothing. Those must NOT be indexed for coalescing:
  // indexing them under id 0 would make every such command collide with every
  // other one. Returning 0 as an explicit "not order-scoped" sentinel lets the
  // scheduler skip them with a single `if (client_order_id != 0)`. The real
  // project holds the payload in a std::variant and this accessor is where
  // that variant is inspected.
  [[nodiscard]] ClientOrderId clientOrderId() const noexcept {
    switch (kind) {
      case CommandKind::NewOrder:
      case CommandKind::Cancel:
      case CommandKind::Replace:
        return client_order_id;
      case CommandKind::MassCancel:
      case CommandKind::Heartbeat:
        return 0;
    }
    return 0;
  }
};

[[nodiscard]] inline RateClass classifyCommand(const OrderCommand& command) noexcept {
  switch (command.kind) {
    case CommandKind::NewOrder:   return RateClass::NewOrder;
    case CommandKind::Cancel:     return RateClass::Cancel;
    case CommandKind::Replace:    return RateClass::Replace;
    case CommandKind::MassCancel: return RateClass::MassCancel;
    case CommandKind::Heartbeat:  return RateClass::Session;
  }
  return RateClass::Session;
}

struct RatePolicyConfig {
  Credits session_capacity{100};
  Credits session_refill_per_second{100};
  std::array<Credits, toIndex(RateClass::Count)> class_capacity{20, 100, 50, 50, 5};
  std::array<Credits, toIndex(RateClass::Count)> class_refill_per_second{20, 100, 50, 50, 5};
};

class HierarchicalRatePolicy {
 public:
  HierarchicalRatePolicy(RatePolicyConfig config, TimePoint now)
      : session_bucket_(config.session_capacity, config.session_refill_per_second, now) {
    for (std::size_t i = 0; i < toIndex(RateClass::Count); ++i) {
      class_buckets_[i] = TokenBucket(config.class_capacity[i], config.class_refill_per_second[i], now);
    }
  }

  [[nodiscard]] bool tryAcquire(const OrderCommand& command, TimePoint now) {
    constexpr Credits cost = 1;
    auto& class_bucket = class_buckets_[toIndex(classifyCommand(command))];
    // Two-phase: check BOTH levels before spending EITHER, so a command that
    // fails the second check has not silently consumed the first budget.
    if (session_bucket_.retryAfter(cost, now).count() > 0) return false;
    if (class_bucket.retryAfter(cost, now).count() > 0) return false;
    (void)session_bucket_.tryAcquire(cost, now);
    (void)class_bucket.tryAcquire(cost, now);
    return true;
  }

  [[nodiscard]] std::chrono::nanoseconds retryAfter(const OrderCommand& command, TimePoint now) const {
    constexpr Credits cost = 1;
    return std::max(session_bucket_.retryAfter(cost, now),
                    class_buckets_[toIndex(classifyCommand(command))].retryAfter(cost, now));
  }

 private:
  TokenBucket session_bucket_;
  std::array<TokenBucket, toIndex(RateClass::Count)> class_buckets_{};
};

// =============================================================================
// PART 2 - FixedFifo, with the THREE members that step 6 adds.
// =============================================================================

template <typename T, std::size_t Capacity>
class FixedFifo {
 public:
  static_assert(Capacity > 0, "Capacity must be positive");

  [[nodiscard]] bool push_back(T value) {
    if (full()) return false;
    buffer_[index(head_ + count_)] = std::move(value);
    ++count_;
    return true;
  }
  [[nodiscard]] bool push_front(T value) {
    if (full()) return false;
    head_ = index(head_ + Capacity - 1);
    buffer_[head_] = std::move(value);
    ++count_;
    return true;
  }
  [[nodiscard]] std::optional<T> pop_front() {
    if (empty()) return std::nullopt;
    T value = std::move(buffer_[head_]);
    head_ = index(head_ + 1);
    --count_;
    return value;
  }
  [[nodiscard]] const T* front() const noexcept { return empty() ? nullptr : &buffer_[head_]; }

  // ---- NEW IN STEP 6 -------------------------------------------------------
  // at_slot(): O(1) access to an element by its PHYSICAL buffer index, which
  // is what makes in-place coalescing possible without an O(n) scan.
  //
  // This class deliberately does NOT track whether a slot is live. It cannot:
  // a slot's element may have been popped and the slot reused, and after a
  // move-out the slot still holds a valid-but-unspecified object with all its
  // old field values intact. Liveness is the CALLER's invariant to maintain,
  // via the generation counter. Putting a bounds check here and nothing else
  // is the honest interface: it guarantees memory safety and explicitly does
  // not guarantee semantic validity.
  [[nodiscard]] T* at_slot(std::size_t slot) noexcept {
    return slot < Capacity ? &buffer_[slot] : nullptr;
  }
  [[nodiscard]] const T* at_slot(std::size_t slot) const noexcept {
    return slot < Capacity ? &buffer_[slot] : nullptr;
  }

  // back_slot(): the physical slot of the element just push_back'ed. Only
  // meaningful immediately after a successful push_back - call it later and
  // it names whatever is at the tail now.
  [[nodiscard]] std::size_t back_slot() const noexcept { return index(head_ + count_ - 1); }

  // size(): needed so the scheduler can enforce a per-lane runtime cap that
  // is lower than the compile-time Capacity.
  [[nodiscard]] std::size_t size() const noexcept { return count_; }

  // Carried over from step 5: mutate every live element in FIFO order.
  // Still needed, but now only for the WHOLE-LANE operation
  // (cancelPendingFor), not for the per-enqueue lookup.
  template <typename Fn>
  void for_each_mutable(Fn&& fn) {
    for (std::size_t i = 0; i < count_; ++i) fn(buffer_[index(head_ + i)]);
  }

  [[nodiscard]] bool empty() const noexcept { return count_ == 0; }
  [[nodiscard]] bool full() const noexcept { return count_ == Capacity; }

 private:
  [[nodiscard]] static constexpr std::size_t index(std::size_t i) noexcept { return i % Capacity; }
  std::array<T, Capacity> buffer_{};
  std::size_t head_{0};
  std::size_t count_{0};
};

// =============================================================================
// PART 3 - BackpressurePolicy, widened from 3 actions to 5.
//
// Step 5 had Accept / RejectUpstream / EscalateRisk. The two additions express
// intents the three-value version had to fake:
//   Coalesce    - "you are congested, but this KIND of command is inherently
//                  coalescable, so try that before refusing." Replace is the
//                  only such kind: replacing a replace loses nothing.
//   DropLocally - "this can be resolved without the wire at all." The
//                  scheduler maps it to ResolvedLocally.
// Reserves matter: Cancel and MassCancel get capacity ABOVE the nominal
// limit, because the one thing that must never be refused is your ability to
// stop trading. If even the reserve is gone, EscalateRisk is a different and
// louder signal than "queue full" - it means kill the session.
// =============================================================================

enum class BackpressureAction : std::uint8_t { Accept, Coalesce, RejectUpstream, DropLocally, EscalateRisk };

struct SchedulerCapacity {
  std::size_t emergency_reserve{16};
  std::size_t cancel_reserve{8};
};

class BackpressurePolicy {
 public:
  explicit BackpressurePolicy(SchedulerCapacity capacity) noexcept : capacity_(capacity) {}

  [[nodiscard]] BackpressureAction decide(const OrderCommand& command, std::size_t pending,
                                          std::size_t capacity) const noexcept {
    switch (command.kind) {
      case CommandKind::MassCancel:
        return pending < capacity + capacity_.emergency_reserve ? BackpressureAction::Accept
                                                                : BackpressureAction::EscalateRisk;
      case CommandKind::Cancel:
        return pending < capacity + capacity_.cancel_reserve ? BackpressureAction::Accept
                                                             : BackpressureAction::EscalateRisk;
      case CommandKind::Replace:
        return pending < capacity ? BackpressureAction::Accept : BackpressureAction::Coalesce;
      case CommandKind::NewOrder:
        return pending < capacity ? BackpressureAction::Accept : BackpressureAction::RejectUpstream;
      case CommandKind::Heartbeat:
        break;  // session traffic is never blocked by application backpressure
    }
    return BackpressureAction::Accept;
  }

 private:
  SchedulerCapacity capacity_;
};

// =============================================================================
// PART 4 - CoalescingIndex. The Handle gains a `slot` field in this step.
//
// Step 5's handle was {priority, generation} - enough to FIND an entry by
// scanning one lane and comparing generations. Step 6's handle is
// {priority, slot, generation}: `slot` turns the scan into a direct lookup,
// and `generation` is what makes the direct lookup safe.
//
// Read the field list as a sentence: "for this order, the newest unsent
// command lives in THIS lane, at THIS physical slot, and if the element there
// does not carry THIS generation then my information is stale."
// =============================================================================

class CoalescingIndex {
 public:
  struct Handle {
    Priority      priority{};
    std::uint32_t slot{0};
    std::uint64_t generation{0};
  };

  [[nodiscard]] std::optional<Handle> find(ClientOrderId id) const {
    auto it = latest_.find(id);
    return it == latest_.end() ? std::nullopt : std::optional<Handle>(it->second);
  }
  void insert(ClientOrderId id, Handle handle) { latest_[id] = handle; }
  void erase(ClientOrderId id) { latest_.erase(id); }
  [[nodiscard]] std::size_t size() const noexcept { return latest_.size(); }

 private:
  // Worth naming out loud in an interview: std::unordered_map is node-based,
  // so every lookup is a pointer chase into a separately allocated node and
  // this sits on the enqueue hot path. In production this becomes an
  // open-addressed flat hash map, or - better - client order ids are
  // allocated densely from a counter so the whole thing collapses into a flat
  // array indexed by (id % table_size) with no hashing at all.
  std::unordered_map<ClientOrderId, Handle> latest_;
};

// =============================================================================
// PART 5 - THE SCHEDULER. This is the class that differs from step 5.
// =============================================================================

class OutboundScheduler {
 public:
  // COMPILE-TIME storage per lane. The project uses 4096; this file uses 64 so
  // the demo's stack footprint stays small. Note these are two DIFFERENT
  // numbers on purpose - see per_priority_capacity below.
  static constexpr std::size_t kLaneStorage = 64;

  struct Config {
    // RUNTIME soft cap. Clamped by the constructor so it can only ever LOWER
    // the effective bound, never exceed kLaneStorage and overflow the array.
    // Two numbers exist because the array size must be a compile-time
    // constant, while an operator needs to retune admission without a
    // recompile.
    std::size_t per_priority_capacity{kLaneStorage};
    bool enable_cancel_replace_coalescing{true};
    // If false, a NewOrder arriving into a congested lane is admitted
    // best-effort instead of being rejected fast. Fast rejection is the right
    // default (the strategy learns immediately and can react), but some desks
    // prefer best effort.
    bool reject_new_orders_when_congested{true};
  };

  enum class EnqueueResult : std::uint8_t {
    Accepted,
    Coalesced,            // superseded an older unsent command IN PLACE
    ResolvedLocally,      // NEW IN STEP 6: annihilated, nothing will be sent
    RejectedQueueFull,
    RejectedInvalidState  // NEW IN STEP 6: e.g. a Replace behind an unsent Cancel
  };

  OutboundScheduler(Config config, HierarchicalRatePolicy& rate_policy, BackpressurePolicy& backpressure)
      : config_(config), rate_policy_(rate_policy), backpressure_(backpressure) {
    if (config_.per_priority_capacity == 0 || config_.per_priority_capacity > kLaneStorage) {
      config_.per_priority_capacity = kLaneStorage;
    }
  }

  [[nodiscard]] EnqueueResult enqueue(OrderCommand command) {
    const auto priority = command.priority;
    if (toIndex(priority) >= toIndex(Priority::Count)) return EnqueueResult::RejectedInvalidState;

    const ClientOrderId client_order_id = command.clientOrderId();

    // ---- THE RULE TABLE (all four rows; step 5 had only the first) --------
    // Guarded by client_order_id != 0 so MassCancel and Heartbeat, which are
    // not order-scoped, never participate in coalescing.
    if (config_.enable_cancel_replace_coalescing && client_order_id != 0) {
      if (auto located = locate(client_order_id)) {
        const auto existing_kind = located->pending->command.kind;

        if (command.kind == CommandKind::Replace && existing_kind == CommandKind::Replace) {
          // ROW 1: newest Replace wins, IN PLACE. The lane does not grow and
          // the FIFO position is retained. Bump the generation so any handle
          // taken against the OLD payload is now detectably stale, then
          // repoint the index at the same slot with the new generation.
          const std::uint64_t generation = ++generation_;
          located->pending->command    = std::move(command);
          located->pending->generation = generation;
          coalescing_index_.insert(
              client_order_id,
              CoalescingIndex::Handle{located->handle.priority, located->handle.slot, generation});
          return EnqueueResult::Coalesced;
        }

        if (command.kind == CommandKind::Cancel && existing_kind == CommandKind::Replace) {
          // ROW 2: pulling the order makes amending it pointless. Tombstone
          // the Replace and let the Cancel enqueue normally below. We erase
          // the index entry here because the Cancel's own push will re-insert
          // a fresh handle pointing at the Cancel a few lines down.
          located->pending->cancelled = true;
          coalescing_index_.erase(client_order_id);
        } else if (command.kind == CommandKind::Cancel && existing_kind == CommandKind::NewOrder) {
          // ROW 3: the NewOrder never touched the wire, so the exchange does
          // not know this order exists and there is nothing to cancel. Drop
          // BOTH. Zero messages, zero rate budget, zero round trips.
          //
          // The caller MUST honour ResolvedLocally by forgetting the order in
          // OrderStateStore - no exchange reply will ever arrive to resolve
          // that record, so returning a plain Accepted here would leak a
          // Pending record forever and burn the client order id.
          located->pending->cancelled = true;
          coalescing_index_.erase(client_order_id);
          return EnqueueResult::ResolvedLocally;
        } else if (command.kind == CommandKind::Replace && existing_kind == CommandKind::Cancel) {
          // ROW 4: refuse rather than race our own two commands.
          return EnqueueResult::RejectedInvalidState;
        }
        // Any other pairing (notably NewOrder behind an unsent Cancel) falls
        // through to a normal push. See the header comment on that hole.
      }
    }

    auto& queue = queues_[toIndex(priority)];

    // NEW IN STEP 6: the runtime soft cap actually does something.
    if (queue.size() >= config_.per_priority_capacity) return EnqueueResult::RejectedQueueFull;

    auto action = backpressure_.decide(command, pending_count_, config_.per_priority_capacity);
    // NEW IN STEP 6: the config flag is read rather than merely declared.
    if (action == BackpressureAction::RejectUpstream && command.kind == CommandKind::NewOrder &&
        !config_.reject_new_orders_when_congested) {
      action = BackpressureAction::Accept;
    }
    switch (action) {
      case BackpressureAction::Accept:
        break;  // fall through to the push below
      case BackpressureAction::Coalesce:
        // Congested, and there was nothing to coalesce against - if there had
        // been, we would already have returned Coalesced above. So refuse
        // rather than grow the lane.
        return EnqueueResult::RejectedQueueFull;
      case BackpressureAction::RejectUpstream:
      case BackpressureAction::EscalateRisk:
        return EnqueueResult::RejectedQueueFull;
      case BackpressureAction::DropLocally:
        return EnqueueResult::ResolvedLocally;
    }

    const std::uint64_t generation = ++generation_;
    PendingCommand pending{std::move(command), /*cancelled=*/false, generation};
    if (!queue.push_back(std::move(pending))) return EnqueueResult::RejectedQueueFull;
    ++pending_count_;

    // NEW IN STEP 6: index EVERY order-scoped kind, not just Replace, and
    // record the physical slot alongside the generation. Step 5 only reached
    // this line for Replaces.
    if (client_order_id != 0) {
      coalescing_index_.insert(client_order_id,
                               CoalescingIndex::Handle{priority,
                                                       static_cast<std::uint32_t>(queue.back_slot()),
                                                       generation});
    }
    return EnqueueResult::Accepted;
  }

  // NEW IN STEP 6. Tombstones every unsent command for one order, in EVERY
  // lane. The caller needs this when it learns from OrderStateStore that an
  // order never reached the wire: whatever is still queued for it anywhere
  // must die. Returns how many entries were tombstoned so the caller can tell
  // "there was something to kill" from "nothing was queued".
  std::size_t cancelPendingFor(ClientOrderId client_order_id) {
    if (client_order_id == 0) return 0;
    coalescing_index_.erase(client_order_id);
    std::size_t tombstoned = 0;
    for (auto& queue : queues_) {
      queue.for_each_mutable([&](PendingCommand& pending) {
        if (pending.cancelled) return;
        if (pending.command.clientOrderId() != client_order_id) return;
        pending.cancelled = true;
        ++tombstoned;
      });
    }
    return tombstoned;
  }

  template <typename SendFn>
  std::size_t drain(TimePoint now, SendFn&& send) {
    std::size_t sent = 0;
    for (;;) {
      const auto priority = selectNonEmptyPriority();
      if (!priority) break;

      auto& queue = queues_[toIndex(*priority)];
      auto maybe_pending = queue.pop_front();
      if (!maybe_pending) break;
      PendingCommand pending = std::move(*maybe_pending);

      if (pending.cancelled) {
        --pending_count_;
        // NEW IN STEP 6: generation-GUARDED erase. Step 5 erased
        // unconditionally, which was safe there and is a bug here.
        eraseIndexIfPointsTo(pending.command.clientOrderId(), pending.generation);
        continue;  // tombstoned: skipped without spending any rate budget
      }

      if (!rate_policy_.tryAcquire(pending.command, now)) {
        // Put it back at the FRONT of its own lane so ordering survives, then
        // stop the whole drain so lower-priority lanes cannot jump ahead of a
        // throttled higher-priority command. push_front returns the element
        // to the SAME physical slot, so any index handle stays valid - that is
        // the property that makes slot-based handles usable at all.
        (void)queue.push_front(std::move(pending));
        break;
      }

      eraseIndexIfPointsTo(pending.command.clientOrderId(), pending.generation);
      --pending_count_;
      send(std::move(pending.command));
      ++sent;
    }
    return sent;
  }

  [[nodiscard]] std::optional<TimePoint> nextEligibleTime(TimePoint now) const {
    std::optional<std::chrono::nanoseconds> soonest;
    for (std::size_t i = 0; i < toIndex(Priority::Count); ++i) {
      const auto* pending = queues_[i].front();
      if (!pending || pending->cancelled) continue;
      const auto wait = rate_policy_.retryAfter(pending->command, now);
      if (!soonest || wait < *soonest) soonest = wait;
    }
    return soonest ? std::optional<TimePoint>(now + *soonest) : std::nullopt;
  }

  [[nodiscard]] std::size_t pending() const noexcept { return pending_count_; }
  [[nodiscard]] std::size_t coalescingIndexSize() const noexcept { return coalescing_index_.size(); }

 private:
  struct PendingCommand {
    OrderCommand  command;
    bool          cancelled{false};
    std::uint64_t generation{0};
  };

  struct Located {
    PendingCommand*         pending;
    CoalescingIndex::Handle handle;
  };

  // NEW IN STEP 6. Resolves an index handle to a LIVE, VERIFIED element.
  // Four checks, each guarding a distinct failure:
  //   1. lane index in range      - defends against a corrupt/garbage handle
  //   2. generation matches       - the slot was reused by another command
  //   3. not tombstoned           - the entry is already dead
  //   4. client order id matches  - belt and braces; catches a generation
  //                                 collision or a logic error above
  // Any failure means "this order has no coalescable pending command", which
  // degrades gracefully into a normal push. Failing OPEN like this is the
  // right call: a missed coalescing opportunity costs one extra message,
  // whereas a wrong overwrite sends the wrong payload under the wrong id.
  [[nodiscard]] std::optional<Located> locate(ClientOrderId client_order_id) {
    const auto handle = coalescing_index_.find(client_order_id);
    if (!handle) return std::nullopt;
    if (toIndex(handle->priority) >= toIndex(Priority::Count)) return std::nullopt;
    auto* pending = queues_[toIndex(handle->priority)].at_slot(handle->slot);
    if (!pending) return std::nullopt;
    if (pending->generation != handle->generation) return std::nullopt;  // slot reused
    if (pending->cancelled) return std::nullopt;
    if (pending->command.clientOrderId() != client_order_id) return std::nullopt;
    return Located{pending, *handle};
  }

  // NEW IN STEP 6, and the single most subtle line in the file. Erase the
  // index entry for this order ONLY IF it still names this exact generation.
  //
  // Why the guard is mandatory now: the index spans lanes, so the entry for
  // order X may name a generation that lives in a lane you are NOT currently
  // draining. Erasing unconditionally would delete a live, needed handle.
  // Concretely (demo 8 in main): a Cancel for X is sent from the Cancel lane
  // while a NewOrder for X is still queued in the NewOrder lane. If sending
  // the Cancel wiped X's index entry, a subsequent Cancel for X would find
  // nothing to annihilate and would be TRANSMITTED - a cancel for an order
  // the exchange has never seen.
  //
  // Why step 5 did not need it: only Replaces were indexed and they all lived
  // in one lane, so no cross-lane stale entry could exist.
  //
  // This claim is not hand-waving, and you should verify it yourself: replace
  // the guarded erase below with an unconditional
  // coalescing_index_.erase(client_order_id) and exactly two assertions in
  // demo 8 fail. The second failure is the damaging one - the follow-up Cancel
  // stops returning ResolvedLocally and gets queued for TRANSMISSION instead.
  // That is the bug, made visible in thirty seconds.
  void eraseIndexIfPointsTo(ClientOrderId client_order_id, std::uint64_t generation) {
    if (client_order_id == 0) return;
    const auto handle = coalescing_index_.find(client_order_id);
    if (handle && handle->generation == generation) coalescing_index_.erase(client_order_id);
  }

  [[nodiscard]] std::optional<Priority> selectNonEmptyPriority() const {
    for (std::size_t i = 0; i < toIndex(Priority::Count); ++i) {
      if (!queues_[i].empty()) return static_cast<Priority>(i);
    }
    return std::nullopt;
  }

  Config config_;
  HierarchicalRatePolicy& rate_policy_;
  BackpressurePolicy& backpressure_;

  std::array<FixedFifo<PendingCommand, kLaneStorage>, toIndex(Priority::Count)> queues_;
  CoalescingIndex coalescing_index_;
  std::size_t pending_count_{0};
  std::uint64_t generation_{0};
};

// =============================================================================
// PART 6 - main(): one demo per new mechanism, each asserted.
// =============================================================================

namespace {

int g_pass = 0;
int g_fail = 0;

void check(bool condition, const char* what) {
  if (condition) {
    ++g_pass;
    std::cout << "  [PASS] " << what << "\n";
  } else {
    ++g_fail;
    std::cout << "  [FAIL] " << what << "\n";
  }
}

OrderCommand cmd(CommandKind kind, Priority priority, ClientOrderId id, double price = 0.0) {
  OrderCommand c{};
  c.kind = kind;
  c.priority = priority;
  c.client_order_id = id;
  c.replace_price = price;
  return c;
}

RatePolicyConfig permissive() {
  RatePolicyConfig config{};
  for (std::size_t i = 0; i < toIndex(RateClass::Count); ++i) {
    config.class_capacity[i] = 1000;
    config.class_refill_per_second[i] = 1000;
  }
  config.session_capacity = 1000;
  config.session_refill_per_second = 1000;
  return config;
}

}  // namespace

int main() {
  const TimePoint now = Clock::now();
  using ER = OutboundScheduler::EnqueueResult;

  // ---- DEMO 1: in-place overwrite (rule row 1) ----------------------------
  // The queue must NOT grow, and the OLDER price must never reach the wire.
  {
    std::cout << "DEMO 1 - Replace over Replace: overwritten in place\n";
    auto rate_config = permissive();
    HierarchicalRatePolicy rate_policy(rate_config, now);
    BackpressurePolicy backpressure(SchedulerCapacity{});
    OutboundScheduler scheduler(OutboundScheduler::Config{}, rate_policy, backpressure);

    check(scheduler.enqueue(cmd(CommandKind::Replace, Priority::Replace, 7, 100.0)) == ER::Accepted,
          "first Replace is Accepted");
    check(scheduler.enqueue(cmd(CommandKind::Replace, Priority::Replace, 7, 105.0)) == ER::Coalesced,
          "second Replace for the same order returns Coalesced");
    check(scheduler.pending() == 1,
          "the lane did NOT grow - step 5 would have 2 entries here (1 live + 1 tombstone)");

    double sent_price = 0.0;
    std::size_t sent_count = 0;
    (void)scheduler.drain(now, [&](OrderCommand c) {
      sent_price = c.replace_price;
      ++sent_count;
    });
    check(sent_count == 1 && sent_price == 105.0, "only the NEWEST price reached the wire");
    check(scheduler.coalescingIndexSize() == 0, "index entry erased once the command was sent");
  }

  // ---- DEMO 2: Cancel supersedes a queued Replace (rule row 2) ------------
  {
    std::cout << "DEMO 2 - Cancel over Replace: Replace tombstoned\n";
    auto rate_config = permissive();
    HierarchicalRatePolicy rate_policy(rate_config, now);
    BackpressurePolicy backpressure(SchedulerCapacity{});
    OutboundScheduler scheduler(OutboundScheduler::Config{}, rate_policy, backpressure);

    (void)scheduler.enqueue(cmd(CommandKind::Replace, Priority::Replace, 8, 100.0));
    check(scheduler.enqueue(cmd(CommandKind::Cancel, Priority::Cancel, 8)) == ER::Accepted,
          "the Cancel is accepted (it MUST go out - only the exchange can pull a resting order)");

    std::size_t replaces = 0, cancels = 0;
    (void)scheduler.drain(now, [&](OrderCommand c) {
      if (c.kind == CommandKind::Replace) ++replaces;
      if (c.kind == CommandKind::Cancel) ++cancels;
    });
    check(cancels == 1 && replaces == 0, "only the Cancel was sent; the Replace was skipped for free");
    check(scheduler.pending() == 0, "the tombstone was accounted for, not leaked");
  }

  // ---- DEMO 3: annihilation (rule row 3) - the highest-value rule ---------
  {
    std::cout << "DEMO 3 - Cancel over an UNSENT NewOrder: both annihilated\n";
    auto rate_config = permissive();
    HierarchicalRatePolicy rate_policy(rate_config, now);
    BackpressurePolicy backpressure(SchedulerCapacity{});
    OutboundScheduler scheduler(OutboundScheduler::Config{}, rate_policy, backpressure);

    (void)scheduler.enqueue(cmd(CommandKind::NewOrder, Priority::NewOrder, 9));
    check(scheduler.enqueue(cmd(CommandKind::Cancel, Priority::Cancel, 9)) == ER::ResolvedLocally,
          "returns ResolvedLocally - a DISTINCT result, because the caller must forget the order");
    check(scheduler.drain(now, [](OrderCommand) {}) == 0,
          "ZERO messages sent: no NewOrder, no Cancel, no round trip, no rate budget");
    check(scheduler.pending() == 0, "nothing left queued");
  }

  // ---- DEMO 4: refusal (rule row 4) --------------------------------------
  {
    std::cout << "DEMO 4 - Replace behind an unsent Cancel: refused\n";
    auto rate_config = permissive();
    HierarchicalRatePolicy rate_policy(rate_config, now);
    BackpressurePolicy backpressure(SchedulerCapacity{});
    OutboundScheduler scheduler(OutboundScheduler::Config{}, rate_policy, backpressure);

    (void)scheduler.enqueue(cmd(CommandKind::Cancel, Priority::Cancel, 10));
    check(scheduler.enqueue(cmd(CommandKind::Replace, Priority::Replace, 10, 101.0)) ==
              ER::RejectedInvalidState,
          "amending an order we already decided to pull is refused, not raced");
  }

  // ---- DEMO 5: the generation guard inside locate() -----------------------
  // After a Replace is SENT, its slot is free and may be reused. A later
  // Replace for the same order must be Accepted as a fresh entry, and must
  // never overwrite whatever now occupies that slot.
  {
    std::cout << "DEMO 5 - a sent command's slot is not reused as a coalescing target\n";
    auto rate_config = permissive();
    HierarchicalRatePolicy rate_policy(rate_config, now);
    BackpressurePolicy backpressure(SchedulerCapacity{});
    OutboundScheduler scheduler(OutboundScheduler::Config{}, rate_policy, backpressure);

    (void)scheduler.enqueue(cmd(CommandKind::Replace, Priority::Replace, 11, 100.0));
    (void)scheduler.drain(now, [](OrderCommand) {});
    check(scheduler.enqueue(cmd(CommandKind::Replace, Priority::Replace, 11, 110.0)) == ER::Accepted,
          "a Replace after the previous one was sent is a NEW entry, not a coalesce");
    check(scheduler.pending() == 1, "and it really is queued");
  }

  // ---- DEMO 6: cancelPendingFor walks every lane -------------------------
  {
    std::cout << "DEMO 6 - cancelPendingFor tombstones across lanes\n";
    auto rate_config = permissive();
    HierarchicalRatePolicy rate_policy(rate_config, now);
    BackpressurePolicy backpressure(SchedulerCapacity{});
    OutboundScheduler scheduler(OutboundScheduler::Config{}, rate_policy, backpressure);

    (void)scheduler.enqueue(cmd(CommandKind::NewOrder, Priority::NewOrder, 12));
    (void)scheduler.enqueue(cmd(CommandKind::NewOrder, Priority::Emergency, 12));  // same order, other lane
    check(scheduler.cancelPendingFor(12) == 2, "both lanes were walked and both entries tombstoned");
    check(scheduler.drain(now, [](OrderCommand) {}) == 0, "neither was transmitted");
    check(scheduler.pending() == 0, "and the pending count is correct afterwards");
  }

  // ---- DEMO 7: per_priority_capacity as a runtime cap --------------------
  {
    std::cout << "DEMO 7 - the runtime soft cap is enforced per lane\n";
    auto rate_config = permissive();
    HierarchicalRatePolicy rate_policy(rate_config, now);
    BackpressurePolicy backpressure(SchedulerCapacity{});
    OutboundScheduler::Config config{};
    config.per_priority_capacity = 2;  // far below kLaneStorage
    OutboundScheduler scheduler(config, rate_policy, backpressure);

    (void)scheduler.enqueue(cmd(CommandKind::NewOrder, Priority::NewOrder, 21));
    (void)scheduler.enqueue(cmd(CommandKind::NewOrder, Priority::NewOrder, 22));
    check(scheduler.enqueue(cmd(CommandKind::NewOrder, Priority::NewOrder, 23)) == ER::RejectedQueueFull,
          "the third NewOrder is refused at the runtime cap, not at kLaneStorage");
    check(scheduler.enqueue(cmd(CommandKind::Cancel, Priority::Cancel, 24)) == ER::Accepted,
          "the cap is PER LANE, so the Cancel lane still has room (cancels must not be starved)");
  }

  // ---- DEMO 8: WHY eraseIndexIfPointsTo NEEDS THE GENERATION GUARD -------
  // This is the case that step 5 could not produce and that step 6 must
  // survive. We deliberately interleave two commands for the same order into
  // DIFFERENT lanes, then send one while the other stays queued.
  //
  // Reachability note: a Cancel being queued before the NewOrder it refers to
  // requires either client order id reuse or two strategy threads racing into
  // the multi-producer ingress ring. Both happen. The guard exists exactly for
  // the interleavings you did not plan for.
  {
    std::cout << "DEMO 8 - cross-lane stale entry: the generation guard earns its keep\n";
    auto rate_config = permissive();
    // Throttle the NewOrder class to 1 credit so the queued NewOrder CANNOT
    // be drained in the same call as the Cancel, leaving it in place.
    rate_config.class_capacity[toIndex(RateClass::NewOrder)] = 1;
    rate_config.class_refill_per_second[toIndex(RateClass::NewOrder)] = 1;
    HierarchicalRatePolicy rate_policy(rate_config, now);
    BackpressurePolicy backpressure(SchedulerCapacity{});
    OutboundScheduler scheduler(OutboundScheduler::Config{}, rate_policy, backpressure);

    // Burn the single NewOrder credit so the NewOrder below cannot be sent.
    (void)rate_policy.tryAcquire(cmd(CommandKind::NewOrder, Priority::NewOrder, 999), now);

    const ClientOrderId id = 42;
    check(scheduler.enqueue(cmd(CommandKind::Cancel, Priority::Cancel, id)) == ER::Accepted,
          "a Cancel for order 42 is queued in the Cancel lane (generation G1)");
    check(scheduler.enqueue(cmd(CommandKind::NewOrder, Priority::NewOrder, id)) == ER::Accepted,
          "a NewOrder for order 42 lands in the NewOrder lane (generation G2); index now names G2");

    // Drain: the Cancel lane has higher priority, so the Cancel (G1) goes out
    // while the NewOrder (G2) stays throttled in its lane.
    std::size_t sent = scheduler.drain(now, [](OrderCommand) {});
    check(sent == 1, "only the Cancel was sent; the NewOrder is still throttled and queued");
    check(scheduler.pending() == 1, "the NewOrder is genuinely still pending");

    // THE POINT: sending G1 must NOT erase the index entry, because the entry
    // names G2, which is still live in another lane.
    check(scheduler.coalescingIndexSize() == 1,
          "the index entry SURVIVED - an unconditional erase (step 5's version) would have wiped it");

    // And the observable consequence of it surviving: a further Cancel for 42
    // still finds the unsent NewOrder and annihilates it locally. With the
    // entry wrongly erased, this Cancel would be TRANSMITTED - a cancel for an
    // order the exchange has never seen.
    check(scheduler.enqueue(cmd(CommandKind::Cancel, Priority::Cancel, id)) == ER::ResolvedLocally,
          "so the unsent NewOrder is still findable and gets annihilated instead of cancelled on the wire");
  }

  // ---- DEMO 9: nextEligibleTime, so the event loop can sleep -------------
  {
    std::cout << "DEMO 9 - nextEligibleTime lets the event loop sleep instead of spin\n";
    auto rate_config = permissive();
    rate_config.class_capacity[toIndex(RateClass::NewOrder)] = 1;
    rate_config.class_refill_per_second[toIndex(RateClass::NewOrder)] = 1;
    HierarchicalRatePolicy rate_policy(rate_config, now);
    BackpressurePolicy backpressure(SchedulerCapacity{});
    OutboundScheduler scheduler(OutboundScheduler::Config{}, rate_policy, backpressure);

    check(!scheduler.nextEligibleTime(now).has_value(),
          "nullopt when every lane is empty: the loop may block indefinitely");

    (void)scheduler.enqueue(cmd(CommandKind::NewOrder, Priority::NewOrder, 90));
    (void)scheduler.enqueue(cmd(CommandKind::NewOrder, Priority::NewOrder, 91));
    (void)scheduler.drain(now, [](OrderCommand) {});
    check(scheduler.pending() == 1, "the second NewOrder is throttled and stays queued");

    const auto wake = scheduler.nextEligibleTime(now);
    check(wake.has_value() && *wake > now,
          "a concrete future wake-up time: feed this to epoll_wait or a timerfd, do not spin");
  }

  std::cout << "\n" << g_pass << " passed, " << g_fail << " failed\n";
  return g_fail == 0 ? 0 : 1;
}
