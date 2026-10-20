import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import FancyBboxPatch, FancyArrowPatch, Circle

def generate_matching_engine_diagram(output_path="matching_engine_whiteboard_clean.png"):
    fig, ax = plt.subplots(figsize=(24, 16), dpi=300)
    ax.set_xlim(0, 26)
    ax.set_ylim(0, 16.5)
    ax.axis("off")

    # Dark background styling
    fig.patch.set_facecolor("#0b1120")
    ax.set_facecolor("#0b1120")

    def draw_card(x, y, w, h, title, bullets=[], badge="", fc="#1e293b", ec="#38bdf8", lw=2.0, 
                  title_color="#f8fafc", title_fs=11.5, badge_fc="#38bdf8", badge_tc="#0f172a", zorder=2):
        patch = FancyBboxPatch((x, y), w, h,
                               boxstyle="round,pad=0.04,rounding_size=0.08",
                               linewidth=lw, edgecolor=ec, facecolor=fc, zorder=zorder)
        ax.add_patch(patch)
        
        # Title & Badge
        tx = x + 0.35
        ty = y + h - 0.42
        ax.text(tx, ty, title, ha="left", va="top", fontsize=title_fs, weight="bold", color=title_color, zorder=zorder+1)
        
        if badge:
            bx = x + w - 0.35
            ax.text(bx, ty, badge, ha="right", va="top", fontsize=8.5, weight="bold", color=badge_tc,
                    bbox=dict(boxstyle="round,pad=0.22", fc=badge_fc, ec="none"), zorder=zorder+1)
            
        # Render Bullets
        curr_y = ty - 0.52
        for b in bullets:
            if b.startswith("•") or b.startswith("-"):
                ax.text(tx + 0.1, curr_y, b, ha="left", va="top", fontsize=9.2, color="#cbd5e1", zorder=zorder+1)
            elif b.startswith("Stage") or b.startswith("Order") or b.startswith("Rule") or b.startswith("Price"):
                ax.text(tx + 0.1, curr_y, b, ha="left", va="top", fontsize=9.2, weight="bold", color="#f1f5f9", zorder=zorder+1)
            elif b.startswith("  "):
                ax.text(tx + 0.35, curr_y, b.strip(), ha="left", va="top", fontsize=8.5, color="#94a3b8", zorder=zorder+1)
            else:
                ax.text(tx, curr_y, b, ha="left", va="top", fontsize=9.2, color="#94a3b8", zorder=zorder+1)
            curr_y -= 0.34
        return patch

    def draw_arrow(xy_from, xy_to, color="#38bdf8", lw=2.5, cs="arc3,rad=0.0", ls="-"):
        a = FancyArrowPatch(xy_from, xy_to, arrowstyle="-|>", mutation_scale=18,
                             color=color, lw=lw, connectionstyle=cs, linestyle=ls, zorder=6)
        ax.add_patch(a)

    def draw_step_badge(x, y, num, color="#f59e0b", zorder=8):
        c = Circle((x, y), 0.28, facecolor=color, edgecolor="#ffffff", linewidth=1.6, zorder=zorder)
        ax.add_patch(c)
        ax.text(x, y, str(num), ha="center", va="center", fontsize=11, weight="bold", color="#ffffff", zorder=zorder+1)

    # Title Header
    ax.text(13, 15.8, "MATCHING ENGINE (ORDER BOOK & EXECUTION) — WHITEBOARD DESIGN", 
            ha="center", va="center", fontsize=17, weight="bold", color="#f8fafc")
    ax.text(13, 15.3, "Sequenced Ingress, Price-Time (FIFO) Matching Core, Order Pool & Deterministic Dual Fanout",
            ha="center", va="center", fontsize=11.5, color="#38bdf8")

    # 1. Gateway Ingress
    draw_card(0.6, 7.8, 3.8, 6.8, "GATEWAY INGRESS", [
        "Participant Order Entry:",
        "",
        "• Gateway Session A",
        "  submit(New, Cancel, Replace)",
        "",
        "• Gateway Session B",
        "  submit(New, Cancel, Replace)",
        "",
        "• Market Maker Port C",
        "  Mass quote & cancel batch",
        "",
        "• Pre-Trade Risk Gateway",
        "  Credit / Margin controls"
    ], badge="GATEWAYS", fc="#1e1b4b", ec="#818cf8", lw=2.0, title_color="#c7d2fe", badge_fc="#818cf8", badge_tc="#ffffff")

    draw_card(4.9, 8.8, 3.8, 5.0, "Command Sequencer", [
        "MpscBoundedRing<OrderCmd>",
        "",
        "• Total Ingress Ordering",
        "• Assigns Engine SeqNum",
        "• Atomic hardware timestamping",
        "• Lock-free, zero allocation",
        "• Bounded queue backpressure"
    ], badge="MPSC SEQUENCER", fc="#064e3b", ec="#34d399", lw=2.2, title_color="#6ee7b7", badge_fc="#34d399", badge_tc="#064e3b")

    draw_arrow((4.4, 11.3), (4.9, 11.3), color="#818cf8", lw=2.5)

    # 2. MatchingEngine Core (Single Owner)
    sx, sy, sw, sh = 9.2, 1.8, 16.2, 12.8
    engine_box = FancyBboxPatch((sx, sy), sw, sh, boxstyle="round,pad=0.04,rounding_size=0.08",
                               linewidth=3.2, edgecolor="#38bdf8", facecolor="#081026", zorder=1)
    ax.add_patch(engine_box)
    ax.text(sx + 0.5, sy + sh - 0.45, "MatchingEngine Core  [SINGLE OWNER / MATCH THREAD]", 
            ha="left", va="top", fontsize=14, weight="bold", color="#38bdf8", zorder=3)
    ax.text(sx + 0.5, sy + sh - 0.90, "Runs pinned to an isolated CPU core. Owns limit order books, price ladders, and execution matching with ZERO LOCKS.", 
            ha="left", va="top", fontsize=10, color="#94a3b8", zorder=3)

    # Row 1: Validation & Index
    draw_card(9.6, 10.5, 7.4, 3.1, "OrderValidator & InstrumentMap", [
        "• Order Parameter Checks (Price > 0, Qty > 0, Ticks)",
        "• Instrument State: Trading, Pre-Open, Auction, Halted",
        "• OrderType Dispatch: Limit, Market, IOC, FOK, Post-Only",
        "• SecurityID -> OrderBook* direct index lookup"
    ], badge="VALIDATOR", fc="#1e293b", ec="#c084fc", lw=1.8, title_color="#e9d5ff", badge_fc="#c084fc", badge_tc="#1e1b4b")

    draw_card(17.4, 10.5, 7.6, 3.1, "OrderIndex & Id Mapping", [
        "• ClOrdId / ServerOrderId -> OrderNode* map",
        "• Open-addressing Robin Hood hash table",
        "• O(1) in-place cancel/replace lookup",
        "• Rejects unknown OrderId / Duplicate ClOrdId"
    ], badge="ORDER INDEX", fc="#1e293b", ec="#c084fc", lw=1.8, title_color="#e9d5ff", badge_fc="#c084fc", badge_tc="#1e1b4b")

    # Row 2: Matching Core
    schx, schy, schw, schh = 9.6, 5.2, 15.4, 4.8
    match_box = FancyBboxPatch((schx, schy), schw, schh, boxstyle="round,pad=0.04,rounding_size=0.06",
                               linewidth=2.4, edgecolor="#14b8a6", facecolor="#042f2e", zorder=2)
    ax.add_patch(match_box)
    ax.text(schx + 0.4, schy + schh - 0.4, "OrderBook & Matching Engine Core (Price-Time Priority)", 
            ha="left", va="top", fontsize=12.5, weight="bold", color="#5eead4", zorder=3)
    ax.text(schx + 0.4, schy + schh - 0.8, "Executes incoming aggressive orders against resting liquidity; rests unfulfilled passive volume in FIFO queues.", 
            ha="left", va="top", fontsize=9.5, color="#99f6e4", zorder=3)

    draw_card(9.9, 5.5, 7.2, 3.7, "Bids & Asks Price Ladders", [
        "Price Priority (Bids: Descending, Asks: Ascending):",
        "• Doubly-linked PriceLevel ladder or Radix Tree",
        "• PriceLevel: aggregated volume, order count, FIFO queue",
        "• Order Queue: oldest order at level matches first",
        "",
        "• Instant BBO (Best Bid & Offer) pointers",
        "• Zero-cost spread & cross-check detection"
    ], badge="PRICE-TIME FIFO", fc="#134e4a", ec="#2dd4bf", lw=1.5, title_color="#ccfbf1", badge_fc="#2dd4bf", badge_tc="#042f2e")

    draw_card(17.4, 7.4, 7.3, 1.8, "Matching Logic & Rules Engine", [
        "• Crossing Check: (incoming buy >= ask) or (sell <= bid)",
        "• Partial Fills: decrements resting order & creates Trade",
        "• Time-In-Force: IOC (drop remainder), Post-Only (reject cross)"
    ], badge="EXECUTION RULES", fc="#134e4a", ec="#2dd4bf", lw=1.5, title_color="#ccfbf1", badge_fc="#2dd4bf", badge_tc="#042f2e")

    draw_card(17.4, 5.5, 7.3, 1.75, "NodePool & Preallocated Arena", [
        "• Preallocated memory arena for Order & PriceLevel nodes",
        "• Free-list recycled nodes (zero malloc on hot path)",
        "• Intrusive linked lists for minimal cache-line overhead"
    ], badge="MEMORY POOL", fc="#134e4a", ec="#2dd4bf", lw=1.5, title_color="#ccfbf1", badge_fc="#2dd4bf", badge_tc="#042f2e")

    # Row 3: Event Egress
    draw_card(9.6, 2.2, 4.8, 2.6, "ExecutionReporter", [
        "• Private Execution Reports",
        "• Fill / Partial / Ack / Reject",
        "• Routes directly to Session Gateway",
        "• Targeted per Participant ID"
    ], badge="PRIVATE EGRESS", fc="#4c0519", ec="#f43f5e", lw=1.8, title_color="#fecdd3", badge_fc="#f43f5e", badge_tc="#ffffff")

    draw_card(14.8, 2.2, 4.8, 2.6, "EngineJournal (WAL)", [
        "• Deterministic event journal",
        "• Appends raw commands + trades",
        "• Replay trail for crash recovery",
        "• Memory-mapped / async flush"
    ], badge="PERSISTENCE", fc="#4c0519", ec="#f43f5e", lw=1.8, title_color="#fecdd3", badge_fc="#f43f5e", badge_tc="#ffffff")

    draw_card(20.0, 2.2, 5.0, 2.6, "MarketDataPublisher", [
        "• Public Market Data (ITCH/SBE)",
        "• OrderAdd, Exec, Delete, BBO",
        "• UDP Multicast ring buffer",
        "• Zero leakage of trader IDs"
    ], badge="PUBLIC EGRESS", fc="#172554", ec="#60a5fa", lw=1.8, title_color="#bfdbfe", badge_fc="#60a5fa", badge_tc="#ffffff")

    # Downstream Box
    draw_card(20.0, 0.4, 5.0, 1.2, "EXCHANGE PARTICIPANTS & FEED", [
        "Order Entry Acks & Market Data Multicast"
    ], badge="NETWORK", fc="#000000", ec="#f59e0b", lw=2.2, title_color="#f59e0b", badge_fc="#f59e0b", badge_tc="#000000")

    draw_arrow((22.5, 2.2), (22.5, 1.6), color="#60a5fa", lw=3.2)
    ax.text(22.7, 1.9, "Market Data Multicast", fontsize=9.5, color="#93c5fd", weight="bold")

    # Private Ack Return Path
    draw_card(4.9, 0.4, 3.8, 1.7, "Private Ack SPSC Ring", [
        "SpscBoundedRing<ExecutionReport>",
        "• Engine Core -> Gateway Sessions",
        "• Non-blocking execution delivery"
    ], badge="SPSC RING", fc="#064e3b", ec="#34d399", lw=1.8, title_color="#6ee7b7", badge_fc="#34d399", badge_tc="#064e3b")

    draw_arrow((9.6, 3.5), (8.7, 1.5), color="#f43f5e", lw=2.2, cs="arc3,rad=-0.15")
    draw_arrow((4.9, 1.2), (0.6, 9.2), color="#818cf8", lw=2.0, cs="arc3,rad=0.2", ls="--")
    ax.text(2.6, 4.5, "Private Execution Acks", fontsize=8.8, color="#a5b4fc", weight="bold", ha="center")

    # Hot Path Badges
    draw_arrow((8.7, 11.3), (9.6, 11.8), color="#f59e0b", lw=3.0)
    draw_step_badge(9.1, 12.0, 1)

    draw_arrow((17.0, 12.0), (17.4, 12.0), color="#f59e0b", lw=3.0)
    draw_step_badge(17.2, 12.4, 2)

    draw_arrow((13.3, 10.5), (13.3, 9.2), color="#f59e0b", lw=3.0)
    draw_step_badge(13.8, 9.8, 3)

    draw_step_badge(10.5, 4.5, 4, color="#ef4444")

    draw_arrow((14.4, 3.5), (14.8, 3.5), color="#f59e0b", lw=2.6)
    draw_step_badge(14.6, 4.0, 5)

    draw_arrow((19.6, 3.5), (20.0, 3.5), color="#f59e0b", lw=2.6)
    draw_step_badge(19.8, 4.0, 6)

    # Hot Path Sequence
    draw_card(0.6, 0.4, 3.8, 6.8, "HOT-PATH SEQUENCE", [
        "Step-by-Step Order Lifecycle:",
        "",
        "1. Sequenced Ingress Poll",
        "   Total ordering via MPSC ring",
        "",
        "2. Order Validation & Index",
        "   Check TIF, instrument & ClOrdId",
        "",
        "3. Aggressive Cross Check",
        "   Test best opposite price level",
        "",
        "4. MATCH OR REST (FIFO)",
        "   Generate trades or add to level",
        "",
        "5. Emit Private Ack/Fills",
        "   Route report to entering session",
        "",
        "6. Publish Public Market Data",
        "   Emit ITCH book delta to multicast"
    ], badge="EXECUTION", fc="#1e293b", ec="#f59e0b", lw=2.0, title_color="#f59e0b", badge_fc="#f59e0b", badge_tc="#1e1b4b")

    plt.tight_layout()
    plt.savefig(output_path, dpi=300, bbox_inches="tight", facecolor=fig.get_facecolor())
    plt.close(fig)
    print(f"Diagram saved to {output_path}")

if __name__ == "__main__":
    generate_matching_engine_diagram()
EOF