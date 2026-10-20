// =============================================================================
// mdfeed/publish/recording_publisher.hpp
//
// PURPOSE
//   Test fake publisher: records every published event so tests can assert on the
//   exact sequence of top-of-book changes, depth snapshots and notifications.
//
// RESPONSIBILITY BOUNDARY
//   Recording only. No assertions live here; tests do the asserting.
//
// OWNERSHIP
//   COPIES every event into its own vectors. This is the concrete demonstration of
//   the boundary rule: the publisher is handed a `const&` valid only for the
//   duration of the call, so anything it wants to keep it must own. Because the
//   event types are trivially copyable and self-contained, the copy is a memcpy and
//   there is no aliasing left behind.
//
// CONCURRENCY MODEL
//   Single-threaded test helper.
//
// HOT-PATH STATUS
//   Test only — it allocates (std::vector growth), which is exactly why it is not
//   a production publisher.
//
// KEY INVARIANTS
//   * Recorded order == publication order.
//
// DESIGN ALTERNATIVES
//   * Asserting inside the publisher via callbacks: harder to read than asserting
//     on a recorded transcript after the fact.
// =============================================================================
#pragma once

#include <cstddef>
#include <vector>

#include "mdfeed/publish/publisher.hpp"

namespace mdfeed::publish {

class RecordingPublisher final : public MarketDataPublisher {
public:
    void on_top_of_book(const TopOfBook& tob) noexcept override {
        tops.push_back(tob);  // copy: we are keeping it
    }
    void on_depth(const DepthSnapshot& depth) noexcept override { depths.push_back(depth); }
    void on_book_update(const BookUpdate& update) noexcept override { updates.push_back(update); }

    void clear() noexcept {
        tops.clear();
        depths.clear();
        updates.clear();
    }

    [[nodiscard]] bool empty() const noexcept {
        return tops.empty() && depths.empty() && updates.empty();
    }

    [[nodiscard]] const TopOfBook* last_top() const noexcept {
        return tops.empty() ? nullptr : &tops.back();
    }
    [[nodiscard]] const DepthSnapshot* last_depth() const noexcept {
        return depths.empty() ? nullptr : &depths.back();
    }
    [[nodiscard]] std::size_t count_of(BookUpdateKind kind) const noexcept {
        std::size_t n = 0;
        for (const BookUpdate& u : updates) {
            if (u.kind == kind) {
                ++n;
            }
        }
        return n;
    }

    // Public members: this is a test double, and getters would only add noise.
    std::vector<TopOfBook> tops;
    std::vector<DepthSnapshot> depths;
    std::vector<BookUpdate> updates;
};

}  // namespace mdfeed::publish
