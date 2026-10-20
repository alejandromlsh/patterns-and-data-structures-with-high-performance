"""
Outbound Exchange Gateway — Clean Whiteboard Architecture Diagram Generator
Fixed typography, padding, card dimensions, and text alignment.
"""

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import FancyBboxPatch, FancyArrowPatch, Circle

def generate_whiteboard_diagram(output_path="outbound_gateway_whiteboard_clean.png"):
    fig, ax = plt.subplots(figsize=(24, 16), dpi=300)
    ax.set_xlim(0, 26)
    ax.set_ylim(0, 16.5)
    ax.axis("off")

    # Dark background styling
    fig.patch.set_facecolor("#0b1120")
    ax.set_facecolor("#0b1120")

    def draw_card(x, y, w, h, title, bullets=[], badge="", fc="#1e293b", ec="#38bdf8", lw=2.0, 
                  title_color="#f8fafc", title_fs=12, badge_fc="#38bdf8", badge_tc="#0f172a", zorder=2):
        patch = FancyBboxPatch((x, y), w, h,
                               boxstyle="round,pad=0.04,rounding_size=0.08",
                               linewidth=lw, edgecolor=ec, facecolor=fc, zorder=zorder)
        ax.add_patch(patch)
        
        # Title & Badge
        tx = x + 0.4
        ty = y + h - 0.45
        ax.text(tx, ty, title, ha="left", va="top", fontsize=title_fs, weight="bold", color=title_color, zorder=zorder+1)
        
        if badge:
            bx = x + w - 0.4
            ax.text(bx, ty, badge, ha="right", va="top", fontsize=9, weight="bold", color=badge_tc,
                    bbox=dict(boxstyle="round,pad=0.25", fc=badge_fc, ec="none"), zorder=zorder+1)
            
        # Render Bullets
        curr_y = ty - 0.55
        for b in bullets:
            if b.startswith("•") or b.startswith("-"):
                ax.text(tx + 0.1, curr_y, b, ha="left", va="top", fontsize=9.5, color="#cbd5e1", zorder=zorder+1)
            elif b.startswith("Lane"):
                ax.text(tx + 0.1, curr_y, b, ha="left", va="top", fontsize=9.5, weight="bold", color="#f1f5f9", zorder=zorder+1)
            elif b.startswith("  "):
                ax.text(tx + 0.35, curr_y, b.strip(), ha="left", va="top", fontsize=8.8, color="#94a3b8", zorder=zorder+1)
            else:
                ax.text(tx, curr_y, b, ha="left", va="top", fontsize=9.5, color="#94a3b8", zorder=zorder+1)
            curr_y -= 0.36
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
    ax.text(13, 15.8, "OUTBOUND EXCHANGE GATEWAY — WHITEBOARD ARCHITECTURE DESIGN", 
            ha="center", va="center", fontsize=17, weight="bold", color="#f8fafc")
    ax.text(13, 15.3, "Single-Writer Ownership Boundary, Ingress Topology, Scheduling Hierarchy & Commitment Point",
            ha="center", va="center", fontsize=11.5, color="#38bdf8")

    # ==========================================
    # 1. Producer Threads & Ingress (Left Column)
    # ==========================================
    draw_card(0.6, 7.8, 3.8, 6.8, "PRODUCER THREADS", [
        "Multi-threaded Strategy & Risk:",
        "",
        "• Strategy Engine A (MM)",
        "  calls submit(OrderCommand)",
        "",
        "• Strategy Engine B (Arb)",
        "  calls submit(OrderCommand)",
        "",
        "• Pre-Trade Risk / OMS",
        "  credit & position limit checks"
    ], badge="CONCURRENT", fc="#1e1b4b", ec="#818cf8", lw=2.0, title_color="#c7d2fe", badge_fc="#818cf8", badge_tc="#ffffff")

    draw_card(4.9, 8.8, 3.8, 5.0, "Command Ingress", [
        "MpscBoundedRing<Cmd, N>",
        "",
        "• Multi-Producer, 1-Consumer",
        "• Lock-free atomic sequence",
        "• Cacheline aligned (64B)",
        "• Zero heap alloc on hot-path",
        "• Fast bounded backpressure"
    ], badge="MPSC RING", fc="#064e3b", ec="#34d399", lw=2.2, title_color="#6ee7b7", badge_fc="#34d399", badge_tc="#064e3b")

    draw_arrow((4.4, 11.3), (4.9, 11.3), color="#818cf8", lw=2.5)

    # ==========================================
    # 2. Main Container: ExchangeSession (Single Owner)
    # ==========================================
    sx, sy, sw, sh = 9.2, 1.8, 16.2, 12.8
    session_box = FancyBboxPatch((sx, sy), sw, sh, boxstyle="round,pad=0.04,rounding_size=0.08",
                                linewidth=3.2, edgecolor="#38bdf8", facecolor="#081026", zorder=1)
    ax.add_patch(session_box)
    ax.text(sx + 0.5, sy + sh - 0.45, "ExchangeSession  [SINGLE OWNER / EVENT-LOOP THREAD]", 
            ha="left", va="top", fontsize=14, weight="bold", color="#38bdf8", zorder=3)
    ax.text(sx + 0.5, sy + sh - 0.90, "Runs pinned to an isolated CPU core. Owns all order state, scheduling, sequencing, and socket I/O with ZERO LOCKS.", 
            ha="left", va="top", fontsize=10, color="#94a3b8", zorder=3)

    # Row 1: State & Control Plane
    draw_card(9.6, 10.5, 7.4, 3.1, "OrderStateStore", [
        "• Legality Check: canSend(cmd) before queuing",
        "• State Map: OrderId -> OrderRecord",
        "• Transitions: PendingNew, Live, Filled, Canceled",
        "• Direct array index / Open-addressing hash"
    ], badge="LEGALITY GATE", fc="#1e293b", ec="#c084fc", lw=1.8, title_color="#e9d5ff", badge_fc="#c084fc", badge_tc="#1e1b4b")

    draw_card(17.4, 10.5, 7.6, 3.1, "SessionStateMachine & Heartbeat", [
        "• Connection: Disconnected, Logon, Active, Resend",
        "• canSendApplicationTraffic() gate",
        "• SequenceNumberManager (In/Out MsgSeqNum)",
        "• HeartbeatController (Liveness & TestRequest)"
    ], badge="PROTOCOL STATE", fc="#1e293b", ec="#c084fc", lw=1.8, title_color="#e9d5ff", badge_fc="#c084fc", badge_tc="#1e1b4b")

    # Row 2: OutboundScheduler Cluster
    schx, schy, schw, schh = 9.6, 5.2, 15.4, 4.8
    sch_box = FancyBboxPatch((schx, schy), schw, schh, boxstyle="round,pad=0.04,rounding_size=0.06",
                             linewidth=2.4, edgecolor="#14b8a6", facecolor="#042f2e", zorder=2)
    ax.add_patch(sch_box)
    ax.text(schx + 0.4, schy + schh - 0.4, "OutboundScheduler (Multi-Tier Decision Engine)", 
            ha="left", va="top", fontsize=12.5, weight="bold", color="#5eead4", zorder=3)
    ax.text(schx + 0.4, schy + schh - 0.8, "Coordinates priority queuing, hierarchical rate limits, and coalescing before assigning wire sequence numbers.", 
            ha="left", va="top", fontsize=9.5, color="#99f6e4", zorder=3)

    draw_card(9.9, 5.5, 7.2, 3.7, "Multi-Lane Priority Queues", [
        "Lane 0: Emergency (Mass Cancel / Kill Switch)",
        "Lane 1: Session Control (Logon, Logout, Heartbeat)",
        "Lane 2: Single Cancels (OrderCancelRequest)",
        "Lane 3: New Orders & Amends (OrderNew, Replace)",
        "",
        "• Backing: FixedFifo<PendingCommand, K> per lane",
        "• Strict priority: Lane 0 drained before Lane 3"
    ], badge="STRICT PRIORITY", fc="#134e4a", ec="#2dd4bf", lw=1.5, title_color="#ccfbf1", badge_fc="#2dd4bf", badge_tc="#042f2e")

    draw_card(17.4, 7.4, 7.3, 1.8, "CoalescingIndex", [
        "• OrderId -> Slot index in Priority FIFO",
        "• In-place overwrite for pending modify/cancels",
        "• Eliminates obsolete requests before wire egress"
    ], badge="DEDUPLICATION", fc="#134e4a", ec="#2dd4bf", lw=1.5, title_color="#ccfbf1", badge_fc="#2dd4bf", badge_tc="#042f2e")

    draw_card(17.4, 5.5, 7.3, 1.75, "HierarchicalRatePolicy & Backpressure", [
        "• Global Bucket (e.g. 10k msg/s) & Symbol Bucket (1k msg/s)",
        "• TokenBucket integer clock; zero sleeping on hot-path",
        "• Backpressure: Accept / Coalesce / Drop / Reject"
    ], badge="TOKEN BUCKET", fc="#134e4a", ec="#2dd4bf", lw=1.5, title_color="#ccfbf1", badge_fc="#2dd4bf", badge_tc="#042f2e")

    # Row 3: Egress & Transport Plane
    draw_card(9.6, 2.2, 4.8, 2.6, "MessageEncoder", [
        "• Domain Cmd -> Wire Bytes",
        "• SBE / Binary / FIX / ITCH",
        "• Direct-to-buffer encoding",
        "• Zero temporary copies"
    ], badge="SERIALIZER", fc="#4c0519", ec="#f43f5e", lw=1.8, title_color="#fecdd3", badge_fc="#f43f5e", badge_tc="#ffffff")

    draw_card(14.8, 2.2, 4.8, 2.6, "OutboundJournal", [
        "• Durable append-only WAL",
        "• Persists (SeqNum, WireBytes)",
        "• Deterministic crash recovery",
        "• Memory-mapped / async fsync"
    ], badge="PERSISTENCE", fc="#4c0519", ec="#f43f5e", lw=1.8, title_color="#fecdd3", badge_fc="#f43f5e", badge_tc="#ffffff")

    draw_card(20.0, 2.2, 5.0, 2.6, "ITransportWriter", [
        "• Solarflare EF_VI / DPDK / TCP",
        "• Ring-backed socket buffer",
        "• Non-blocking write & flush",
        "• Handles kernel partial writes"
    ], badge="EGRESS NIC", fc="#172554", ec="#60a5fa", lw=1.8, title_color="#bfdbfe", badge_fc="#60a5fa", badge_tc="#ffffff")

    # Exchange Box
    draw_card(20.0, 0.4, 5.0, 1.2, "EXCHANGE GATEWAY", [
        "Matching Engine / Exchange Order Entry"
    ], badge="EXTERNAL", fc="#000000", ec="#f59e0b", lw=2.2, title_color="#f59e0b", badge_fc="#f59e0b", badge_tc="#000000")

    draw_arrow((22.5, 2.2), (22.5, 1.6), color="#60a5fa", lw=3.2)
    ax.text(22.7, 1.9, "Wire Bytes", fontsize=9.5, color="#93c5fd", weight="bold")

    # Inbound Return Path
    draw_card(4.9, 0.4, 3.8, 1.7, "Inbound SPSC Ring", [
        "SpscBoundedRing<InboundEvent>",
        "• Socket Reader -> Session Thread",
        "• Zero lock SPSC buffer"
    ], badge="SPSC RING", fc="#064e3b", ec="#34d399", lw=1.8, title_color="#6ee7b7", badge_fc="#34d399", badge_tc="#064e3b")

    draw_arrow((20.0, 0.9), (8.7, 0.9), color="#34d399", lw=2.2)
    ax.text(14.3, 1.1, "Inbound Exchange Acks / Rejects / Fills / Session Messages", fontsize=9.5, color="#a7f3d0", ha="center", weight="bold")

    draw_arrow((6.8, 2.1), (9.6, 11.2), color="#34d399", lw=2.2, cs="arc3,rad=0.18", ls="--")
    ax.text(7.6, 6.2, "onInboundEvent()\\nUpdates State & SeqNums", fontsize=9, color="#6ee7b7", weight="bold", ha="center")

    # Hot Path Execution Badges & Arrows
    draw_arrow((8.7, 11.3), (9.6, 11.8), color="#f59e0b", lw=3.0)
    draw_step_badge(9.1, 12.0, 1)

    draw_arrow((13.3, 10.5), (13.3, 9.2), color="#f59e0b", lw=3.0)
    draw_step_badge(13.8, 9.8, 2)

    draw_arrow((13.3, 5.5), (12.0, 4.8), color="#f59e0b", lw=3.0)
    draw_step_badge(13.1, 5.0, 3)

    draw_step_badge(10.5, 4.5, 4, color="#ef4444")

    draw_arrow((14.4, 3.5), (14.8, 3.5), color="#f59e0b", lw=2.6)
    draw_step_badge(14.6, 4.0, 5)

    draw_arrow((19.6, 3.5), (20.0, 3.5), color="#f59e0b", lw=2.6)
    draw_step_badge(19.8, 4.0, 6)

    # Hot Path Step Legend
    draw_card(0.6, 0.4, 3.8, 6.8, "HOT-PATH SEQUENCE", [
        "Step-by-Step Order Lifecycle:",
        "",
        "1. canSend() Legality Gate",
        "   OrderStateStore validation",
        "",
        "2. enqueue() to Priority Lane",
        "   Coalesce if amend/cancel",
        "",
        "3. drain() + Rate Limit Check",
        "   Pop priority + TokenBucket",
        "",
        "4. ALLOCATE SEQNUM (COMMIT!)",
        "   SequenceNumberManager",
        "",
        "5. encode() Wire Bytes",
        "   MessageEncoder to scratch buf",
        "",
        "6. journal & write() to Socket",
        "   WAL log + Transport flush"
    ], badge="EXECUTION", fc="#1e293b", ec="#f59e0b", lw=2.0, title_color="#f59e0b", badge_fc="#f59e0b", badge_tc="#1e1b4b")

    plt.tight_layout()
    plt.savefig(output_path, dpi=300, bbox_inches="tight", facecolor=fig.get_facecolor())
    plt.close(fig)
    print(f"Diagram saved to {output_path}")

if __name__ == "__main__":
    generate_whiteboard_diagram()
