"""
Market Data Feed Handler — Whiteboard Architecture Diagram Generator
Generates a high-resolution, production-grade architecture diagram showing
UDP Multicast/TCP ingress, stream framing, sequence & gap recovery, L3 order book
node-pool memory management, and downstream consumer fanout.
"""

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import FancyBboxPatch, FancyArrowPatch, Circle

def generate_market_data_diagram(output_path="market_data_feed_whiteboard_clean.png"):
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
            elif b.startswith("Stage") or b.startswith("State") or b.startswith("Data"):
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
    ax.text(13, 15.8, "MARKET DATA FEED HANDLER — WHITEBOARD ARCHITECTURE DESIGN", 
            ha="center", va="center", fontsize=17, weight="bold", color="#f8fafc")
    ax.text(13, 15.3, "UDP Live & TCP Recovery Ingress, Stream Framing, Gap Detection, L3 Book State & Consumer Fanout",
            ha="center", va="center", fontsize=11.5, color="#38bdf8")

    # ==========================================
    # 1. Exchange Transports (Left Column)
    # ==========================================
    draw_card(0.6, 7.8, 3.8, 6.8, "EXCHANGE FEEDS", [
        "Market Data Multicast / TCP:",
        "",
        "• UDP Multicast Feed (A & B)",
        "  raw packets via recvmmsg()",
        "  unreliable wire datagrams",
        "",
        "• TCP Snapshot / Replay",
        "  out-of-band recovery stream",
        "  historical gap resolution",
        "",
        "• Direct NIC / Kernel Bypass",
        "  Solarflare EF_VI / DPDK"
    ], badge="EXTERNAL", fc="#1e1b4b", ec="#818cf8", lw=2.0, title_color="#c7d2fe", badge_fc="#818cf8", badge_tc="#ffffff")

    # Transport Reader & Ingress Box
    draw_card(4.9, 8.8, 3.8, 5.0, "Socket Receiver", [
        "DatagramSource / Epoll",
        "",
        "• A/B Line Arbitration (dedup)",
        "• Non-blocking recvmmsg batch",
        "• SpscBoundedRing<RawPacket, N>",
        "• Zero-copy packet ring buffer",
        "• Pushes to Parser/Framer"
    ], badge="INGRESS SPSC", fc="#064e3b", ec="#34d399", lw=2.2, title_color="#6ee7b7", badge_fc="#34d399", badge_tc="#064e3b")

    draw_arrow((4.4, 11.3), (4.9, 11.3), color="#818cf8", lw=2.5)

    # ==========================================
    # 2. Main Big Box: FeedHandler Core (Single Owner Thread)
    # ==========================================
    sx, sy, sw, sh = 9.2, 1.8, 16.2, 12.8
    feed_box = FancyBboxPatch((sx, sy), sw, sh, boxstyle="round,pad=0.04,rounding_size=0.08",
                              linewidth=3.2, edgecolor="#38bdf8", facecolor="#081026", zorder=1)
    ax.add_patch(feed_box)
    ax.text(sx + 0.5, sy + sh - 0.45, "FeedHandler Core  [SINGLE OWNER / PROCESSING THREAD]", 
            ha="left", va="top", fontsize=14, weight="bold", color="#38bdf8", zorder=3)
    ax.text(sx + 0.5, sy + sh - 0.90, "Runs pinned to an isolated CPU core. Owns stream framing, gap tracking, order book state, and fanout with ZERO LOCKS.", 
            ha="left", va="top", fontsize=10, color="#94a3b8", zorder=3)

    # Row 1: Protocol Decoding & Framing
    draw_card(9.6, 10.5, 7.4, 3.1, "StreamFramer & Decoder", [
        "• Packet Header Validation (magic, len, flags)",
        "• Message Slicing & Field Extraction",
        "• Binary / ITCH / SBE Decoders (Zero-copy)",
        "• Emits typed MarketDataEvent (Add, Exec, Cancel)"
    ], badge="PROTOCOL PARSER", fc="#1e293b", ec="#c084fc", lw=1.8, title_color="#e9d5ff", badge_fc="#c084fc", badge_tc="#1e1b4b")

    draw_card(17.4, 10.5, 7.6, 3.1, "SequenceTracker & Recovery", [
        "• Tracks incoming MsgSeqNum per instrument/channel",
        "• Gap Detection: if seq != expected_seq",
        "• State Machine: LIVE -> GAP_BUFFERING -> REPLAY -> LIVE",
        "• Ring-backed recovery buffer & TCP snapshot join"
    ], badge="GAP RECOVERY", fc="#1e293b", ec="#c084fc", lw=1.8, title_color="#e9d5ff", badge_fc="#c084fc", badge_tc="#1e1b4b")

    # Row 2: OrderBookEngine
    schx, schy, schw, schh = 9.6, 5.2, 15.4, 4.8
    book_box = FancyBboxPatch((schx, schy), schw, schh, boxstyle="round,pad=0.04,rounding_size=0.06",
                              linewidth=2.4, edgecolor="#14b8a6", facecolor="#042f2e", zorder=2)
    ax.add_patch(book_box)
    ax.text(schx + 0.4, schy + schh - 0.4, "OrderBook Engine (L2 / L3 Book State & Node Pool)", 
            ha="left", va="top", fontsize=12.5, weight="bold", color="#5eead4", zorder=3)
    ax.text(schx + 0.4, schy + schh - 0.8, "Deterministic order lifecycle updates (Add, Modify, Execute, Cancel) with zero dynamic allocation.", 
            ha="left", va="top", fontsize=9.5, color="#99f6e4", zorder=3)

    draw_card(9.9, 5.5, 7.2, 3.7, "L3 Limit Order Book Structure", [
        "• Bid & Ask Price Ladders (Doubly-linked lists / Radix)",
        "• PriceLevel aggregated volume & order counts",
        "• Order Queue: FIFO time-priority per level",
        "",
        "• Operations: onOrderAdd(), onOrderExecute(),",
        "  onOrderReduce(), onOrderDelete()",
        "• Maintains BBO (Best Bid / Offer) cached pointer"
    ], badge="ORDER BOOK", fc="#134e4a", ec="#2dd4bf", lw=1.5, title_color="#ccfbf1", badge_fc="#2dd4bf", badge_tc="#042f2e")

    draw_card(17.4, 7.4, 7.3, 1.8, "InstrumentMap & OrderId Index", [
        "• Flat array lookup for SecurityID -> OrderBook",
        "• Open-addressing hash table: OrderId -> Node*",
        "• O(1) order lookup without pointer chasing"
    ], badge="O(1) LOOKUP", fc="#134e4a", ec="#2dd4bf", lw=1.5, title_color="#ccfbf1", badge_fc="#2dd4bf", badge_tc="#042f2e")

    draw_card(17.4, 5.5, 7.3, 1.75, "NodePool & Preallocated Arena", [
        "• Preallocated memory arena for Order & Price nodes",
        "• Free-list recycled nodes (zero malloc/free on hot path)",
        "• Cache-friendly contiguous memory layout"
    ], badge="MEMORY POOL", fc="#134e4a", ec="#2dd4bf", lw=1.5, title_color="#ccfbf1", badge_fc="#2dd4bf", badge_tc="#042f2e")

    # Row 3: Event Normalization & Fanout Plane
    draw_card(9.6, 2.2, 4.8, 2.6, "EventNormalizer", [
        "• Internal BBO updates",
        "• Trade & Volume reports",
        "• Canonical book deltas",
        "• Zero-copy event serialization"
    ], badge="NORMALIZER", fc="#4c0519", ec="#f43f5e", lw=1.8, title_color="#fecdd3", badge_fc="#f43f5e", badge_tc="#ffffff")

    draw_card(14.8, 2.2, 4.8, 2.6, "BookSnapshotStore", [
        "• Point-in-time L2/L3 snapshots",
        "• Recovery sync for new clients",
        "• Fast memory-mapped state",
        "• Async background persistence"
    ], badge="SNAPSHOTS", fc="#4c0519", ec="#f43f5e", lw=1.8, title_color="#fecdd3", badge_fc="#f43f5e", badge_tc="#ffffff")

    draw_card(20.0, 2.2, 5.0, 2.6, "ConsumerFanout", [
        "• SPSC Ring per Strategy Consumer",
        "• Non-blocking Disruptor/RingBuffer",
        "• Drop/Backpressure policy",
        "• Zero contention between consumers"
    ], badge="DISRUPTOR / RING", fc="#172554", ec="#60a5fa", lw=1.8, title_color="#bfdbfe", badge_fc="#60a5fa", badge_tc="#ffffff")

    # Downstream Box
    draw_card(20.0, 0.4, 5.0, 1.2, "STRATEGY & RISK ENGINES", [
        "Market Making, Arbitrage & Pricing Models"
    ], badge="INTERNAL", fc="#000000", ec="#f59e0b", lw=2.2, title_color="#f59e0b", badge_fc="#f59e0b", badge_tc="#000000")

    draw_arrow((22.5, 2.2), (22.5, 1.6), color="#60a5fa", lw=3.2)
    ax.text(22.7, 1.9, "Book Deltas", fontsize=9.5, color="#93c5fd", weight="bold")

    # TCP Recovery Feedback Loop
    draw_card(4.9, 0.4, 3.8, 1.7, "TCP Recovery Client", [
        "TcpSnapshotClient",
        "• Requests snapshot & historical replay",
        "• Connects to Exchange TCP Gateway"
    ], badge="TCP CLIENT", fc="#064e3b", ec="#34d399", lw=1.8, title_color="#6ee7b7", badge_fc="#34d399", badge_tc="#064e3b")

    draw_arrow((17.4, 10.5), (8.7, 1.5), color="#34d399", lw=2.2, cs="arc3,rad=-0.15", ls="--")
    ax.text(12.5, 1.0, "Trigger TCP Gap Replay Request", fontsize=9, color="#a7f3d0", weight="bold")
    draw_arrow((4.9, 1.2), (0.6, 9.2), color="#818cf8", lw=2.0, cs="arc3,rad=0.2", ls="--")

    # Hot Path Execution Badges & Arrows
    draw_arrow((8.7, 11.3), (9.6, 11.8), color="#f59e0b", lw=3.0)
    draw_step_badge(9.1, 12.0, 1)

    draw_arrow((17.0, 12.0), (17.4, 12.0), color="#f59e0b", lw=3.0)
    draw_step_badge(17.2, 12.4, 2)

    draw_arrow((13.3, 10.5), (13.3, 9.2), color="#f59e0b", lw=3.0)
    draw_step_badge(13.8, 9.8, 3)

    draw_step_badge(10.5, 4.5, 4, color="#ef4444") # Red commit point badge in book

    draw_arrow((14.4, 3.5), (14.8, 3.5), color="#f59e0b", lw=2.6)
    draw_step_badge(14.6, 4.0, 5)

    draw_arrow((19.6, 3.5), (20.0, 3.5), color="#f59e0b", lw=2.6)
    draw_step_badge(19.8, 4.0, 6)

    # Hot Path Step Legend
    draw_card(0.6, 0.4, 3.8, 6.8, "HOT-PATH SEQUENCE", [
        "Step-by-Step Packet Lifecycle:",
        "",
        "1. recvmmsg() Raw Ingress",
        "   Zero-copy packet ring read",
        "",
        "2. Stream Framing & Slicing",
        "   Magic, length & field parsing",
        "",
        "3. Sequence & Gap Check",
        "   Verify contiguous sequence",
        "",
        "4. MUTATE ORDER BOOK (L3/L2)",
        "   NodePool alloc & list update",
        "",
        "5. Normalize BBO & Deltas",
        "   Canonical event formatting",
        "",
        "6. Fanout via SPSC Rings",
        "   Zero-contention strategy push"
    ], badge="EXECUTION", fc="#1e293b", ec="#f59e0b", lw=2.0, title_color="#f59e0b", badge_fc="#f59e0b", badge_tc="#1e1b4b")

    plt.tight_layout()
    plt.savefig(output_path, dpi=300, bbox_inches="tight", facecolor=fig.get_facecolor())
    plt.close(fig)
    print(f"Diagram saved to {output_path}")

if __name__ == "__main__":
    generate_market_data_diagram()
