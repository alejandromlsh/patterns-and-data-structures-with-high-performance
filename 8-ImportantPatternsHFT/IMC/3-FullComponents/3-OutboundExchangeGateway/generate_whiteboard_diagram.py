"""
Outbound Exchange Gateway — Whiteboard Architecture Diagram Generator
Generates a high-resolution, production-grade architecture diagram showing
thread boundaries, lock-free queues, single-writer state ownership, and hot-path execution.
"""

import os
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import FancyBboxPatch, FancyArrowPatch, Circle

def generate_whiteboard_diagram(output_path="outbound_gateway_whiteboard_design.png"):
    fig, ax = plt.subplots(figsize=(20, 14), dpi=300)
    ax.set_xlim(0, 24)
    ax.set_ylim(0, 15)
    ax.axis("off")

    # Dark background styling for clear contrast and readability
    fig.patch.set_facecolor("#0f172a") # Slate 900
    ax.set_facecolor("#0f172a")

    def draw_box(x, y, w, h, text, subtext="", fc="#1e293b", ec="#38bdf8", lw=2.0, 
                 title_color="#f8fafc", sub_color="#94a3b8", fontsize=11, sub_fontsize=9, 
                 zorder=2, align="center"):
        patch = FancyBboxPatch((x, y), w, h,
                               boxstyle="round,pad=0.03,rounding_size=0.08",
                               linewidth=lw, edgecolor=ec, facecolor=fc, zorder=zorder)
        ax.add_patch(patch)
        if align == "center":
            if subtext:
                ax.text(x + w / 2, y + h / 2 + 0.22, text, ha="center", va="center",
                        fontsize=fontsize, weight="bold", color=title_color, zorder=zorder + 1)
                ax.text(x + w / 2, y + h / 2 - 0.25, subtext, ha="center", va="center",
                        fontsize=sub_fontsize, color=sub_color, zorder=zorder + 1, linespacing=1.2)
            else:
                ax.text(x + w / 2, y + h / 2, text, ha="center", va="center",
                        fontsize=fontsize, weight="bold", color=title_color, zorder=zorder + 1)
        elif align == "top_left":
            ax.text(x + 0.3, y + h - 0.35, text, ha="left", va="top",
                    fontsize=fontsize, weight="bold", color=title_color, zorder=zorder + 1)
            if subtext:
                ax.text(x + 0.3, y + h - 0.75, subtext, ha="left", va="top",
                        fontsize=sub_fontsize, color=sub_color, zorder=zorder + 1, linespacing=1.2)
        return patch

    def draw_arrow(xy_from, xy_to, color="#38bdf8", lw=2.2, cs="arc3,rad=0.0", ls="-"):
        a = FancyArrowPatch(xy_from, xy_to, arrowstyle="-|>", mutation_scale=16,
                             color=color, lw=lw, connectionstyle=cs, linestyle=ls, zorder=5)
        ax.add_patch(a)

    def draw_step_badge(x, y, num, color="#f59e0b", zorder=7):
        c = Circle((x, y), 0.24, facecolor=color, edgecolor="#ffffff", linewidth=1.5, zorder=zorder)
        ax.add_patch(c)
        ax.text(x, y, str(num), ha="center", va="center", fontsize=10, weight="bold", color="#ffffff", zorder=zorder+1)

    # Header
    ax.text(12, 14.3, "OUTBOUND EXCHANGE GATEWAY — WHITEBOARD ARCHITECTURE DESIGN", 
            ha="center", va="center", fontsize=16, weight="bold", color="#f8fafc")
    ax.text(12, 13.85, "Single-Writer Ownership Boundary, Ingress Topology, Scheduling Hierarchy & Commitment Point",
            ha="center", va="center", fontsize=11, color="#38bdf8")

    # ==========================================
    # 1. Producer Threads & Ingress (Left Column)
    # ==========================================
    draw_box(0.6, 6.2, 3.4, 6.8, "PRODUCER THREADS", "Strategy & Risk Engines", 
             fc="#1e1b4b", ec="#818cf8", lw=2.0, title_color="#c7d2fe", align="top_left", fontsize=12)

    draw_box(0.9, 10.4, 2.8, 1.2, "Strategy Engine A", "Alpha Market Maker\\nsubmit(OrderCommand)", 
             fc="#312e81", ec="#a5b4fc", lw=1.5, fontsize=10, sub_fontsize=8)
    draw_box(0.9, 8.8, 2.8, 1.2, "Strategy Engine B", "Cross-Exchange Arb\\nsubmit(OrderCommand)", 
             fc="#312e81", ec="#a5b4fc", lw=1.5, fontsize=10, sub_fontsize=8)
    draw_box(0.9, 7.2, 2.8, 1.2, "Pre-Trade Risk / OMS", "Credit & Clip Limits\\nsubmit(OrderCommand)", 
             fc="#312e81", ec="#a5b4fc", lw=1.5, fontsize=10, sub_fontsize=8)

    draw_box(4.6, 7.6, 3.2, 4.0, "Command Ingress", 
             "MpscBoundedRing<OrderCommand, N>\\n\\n• Multi-Producer, Single-Consumer\\n• Cacheline padded (alignas(64))\\n• Zero allocation on hot path\\n• Bounded backpressure", 
             fc="#064e3b", ec="#34d399", lw=2.2, title_color="#6ee7b7", sub_color="#a7f3d0", fontsize=11, sub_fontsize=8.5)

    draw_arrow((3.7, 11.0), (4.6, 10.0), color="#818cf8")
    draw_arrow((3.7, 9.4), (4.6, 9.6), color="#818cf8")
    draw_arrow((3.7, 7.8), (4.6, 9.2), color="#818cf8")

    # ==========================================
    # 2. Main Container: ExchangeSession (Single Owner Thread)
    # ==========================================
    sx, sy, sw, sh = 8.6, 1.6, 14.8, 11.6
    draw_box(sx, sy, sw, sh, "ExchangeSession  [SINGLE OWNER / EVENT-LOOP THREAD]", 
             "Runs pinned to isolated core. Owns all order state, scheduling, sequencing, and socket writes with ZERO MUTEXES / LOCKS.",
             fc="#0b1329", ec="#38bdf8", lw=3.0, title_color="#38bdf8", sub_color="#94a3b8", align="top_left", fontsize=13, sub_fontsize=9.5)

    # Row A: Control & State Plane
    draw_box(9.0, 9.8, 6.7, 2.2, "OrderStateStore", 
             "• Legality Check: canSend(cmd)\\n• State Map: OrderId -> OrderRecord\\n• Transitions: PendingNew, Live, Filled, Canceled\\n• Direct index / Flat open-addressed hash",
             fc="#1e293b", ec="#c084fc", lw=1.8, title_color="#e9d5ff", sub_color="#cbd5e1", fontsize=10.5, sub_fontsize=8.2, align="top_left")

    draw_box(16.1, 9.8, 6.9, 2.2, "SessionStateMachine & Heartbeat", 
             "• Connection States: Disconnected, Logon, Active, Resend\\n• canSendApplicationTraffic() gate\\n• SequenceNumberManager (Inbound / Outbound counters)\\n• HeartbeatController (Liveness & TestRequest)",
             fc="#1e293b", ec="#c084fc", lw=1.8, title_color="#e9d5ff", sub_color="#cbd5e1", fontsize=10.5, sub_fontsize=8.2, align="top_left")

    # Row B: OutboundScheduler
    schx, schy, schw, schh = 9.0, 5.0, 14.0, 4.4
    draw_box(schx, schy, schw, schh, "OutboundScheduler (Multi-Tier Decision Engine)", 
             "Coordinates priority queuing, rate limits, and command coalescing before assigning wire sequence numbers.",
             fc="#042f2e", ec="#14b8a6", lw=2.2, title_color="#5eead4", sub_color="#99f6e4", align="top_left", fontsize=11.5, sub_fontsize=8.5)

    draw_box(9.3, 5.3, 6.3, 3.2, "Multi-Lane Priority Queues", 
             "Lane 0: Emergency (Mass Cancel / Kill Switch)\\nLane 1: Session Control (Logon, Logout, Heartbeat)\\nLane 2: Single Cancels (OrderCancelRequest)\\nLane 3: New Orders & Amends (OrderNew, Replace)\\nBacking: FixedFifo<PendingCommand, K>",
             fc="#134e4a", ec="#2dd4bf", lw=1.5, title_color="#ccfbf1", sub_color="#e2e8f0", fontsize=10, sub_fontsize=8, align="top_left")

    draw_box(15.9, 6.95, 6.8, 1.55, "CoalescingIndex", 
             "• OrderId -> Slot lookup in Priority FIFO\\n• In-place superseding of pending amends/cancels\\n• Drops obsolete modifications before wire egress",
             fc="#134e4a", ec="#2dd4bf", lw=1.5, title_color="#ccfbf1", sub_color="#e2e8f0", fontsize=9.5, sub_fontsize=8, align="top_left")

    draw_box(15.9, 5.3, 6.8, 1.55, "HierarchicalRatePolicy & Backpressure", 
             "• TokenBucket per Exchange Connection (e.g. 10k msg/s)\\n• TokenBucket per Symbol/Instrument (e.g. 1k msg/s)\\n• tryAcquire() checks; timeToNext() for timer scheduling",
             fc="#134e4a", ec="#2dd4bf", lw=1.5, title_color="#ccfbf1", sub_color="#e2e8f0", fontsize=9.5, sub_fontsize=8, align="top_left")

    # Row C: Egress & Transport
    draw_box(9.0, 2.0, 4.3, 2.5, "MessageEncoder", 
             "• Domain Cmd -> Wire Bytes\\n• SBE / Binary / ITCH / FIX\\n• Direct-to-buffer encoding\\n• Zero temporary allocations",
             fc="#4c0519", ec="#f43f5e", lw=1.8, title_color="#fecdd3", sub_color="#f1f5f9", fontsize=10.5, sub_fontsize=8.2, align="top_left")

    draw_box(13.6, 2.0, 4.3, 2.5, "OutboundJournal", 
             "• Append-only durable write-ahead log\\n• Persists (SeqNum, Payload)\\n• Recovery & audit replay\\n• Memory-mapped / async fsync",
             fc="#4c0519", ec="#f43f5e", lw=1.8, title_color="#fecdd3", sub_color="#f1f5f9", fontsize=10.5, sub_fontsize=8.2, align="top_left")

    draw_box(18.2, 2.0, 4.8, 2.5, "ITransportWriter", 
             "• Non-blocking TCP / DPDK / EF_VI\\n• Ring-backed socket egress buffer\\n• Handles kernel partial-writes\\n• Direct flush to exchange NIC",
             fc="#172554", ec="#60a5fa", lw=1.8, title_color="#bfdbfe", sub_color="#f1f5f9", fontsize=10.5, sub_fontsize=8.2, align="top_left")

    # ==========================================
    # 3. Exchange Order-Entry (Bottom Right)
    # ==========================================
    draw_box(18.2, 0.3, 4.8, 0.9, "EXCHANGE ORDER-ENTRY GATEWAY", "Matching Engine / Exchange Gateway", 
             fc="#000000", ec="#f59e0b", lw=2.0, title_color="#f59e0b", sub_color="#fbbf24", fontsize=10.5, sub_fontsize=8)

    draw_arrow((20.6, 2.0), (20.6, 1.2), color="#60a5fa", lw=3.0)
    ax.text(20.8, 1.55, "Encoded Wire Bytes", fontsize=8.5, color="#93c5fd", weight="bold")

    # Inbound Return Path
    draw_box(4.6, 0.3, 3.2, 1.5, "Inbound SPSC Ring", 
             "SpscBoundedRing<InboundEvent>\\nSocket Reader -> Session Thread", 
             fc="#064e3b", ec="#34d399", lw=1.8, title_color="#6ee7b7", sub_color="#a7f3d0", fontsize=9.5, sub_fontsize=8)

    draw_arrow((18.2, 0.75), (7.8, 0.75), color="#34d399", lw=2.0, cs="arc3,rad=0.0")
    ax.text(13.0, 0.9, "Inbound Exchange Acks / Rejects / Fills / Session Msgs", fontsize=8.5, color="#a7f3d0", ha="center", weight="bold")

    draw_arrow((6.2, 1.8), (9.0, 10.2), color="#34d399", lw=2.0, cs="arc3,rad=0.2")
    ax.text(6.8, 4.5, "onInboundEvent()\\nUpdates State & SeqNums", fontsize=8.5, color="#6ee7b7", weight="bold")

    # ==========================================
    # 4. Hot Path Execution Flow & Badges
    # ==========================================
    draw_arrow((7.8, 9.6), (9.0, 10.9), color="#f59e0b", lw=2.6)
    draw_step_badge(8.3, 10.4, 1)

    draw_arrow((12.35, 9.8), (12.35, 8.5), color="#f59e0b", lw=2.6)
    draw_step_badge(12.7, 9.15, 2)

    draw_arrow((12.45, 5.3), (11.15, 4.5), color="#f59e0b", lw=2.6)
    draw_step_badge(12.0, 4.8, 3)

    draw_step_badge(10.2, 4.5, 4, color="#ef4444") # Red commit point badge

    draw_arrow((13.3, 3.25), (13.6, 3.25), color="#f59e0b", lw=2.4)
    draw_step_badge(13.45, 3.65, 5)

    draw_arrow((17.9, 3.25), (18.2, 3.25), color="#f59e0b", lw=2.4)
    draw_step_badge(18.05, 3.65, 6)

    # Step Legend
    draw_box(0.6, 0.3, 3.4, 5.5, "HOT-PATH SEQUENCE", 
             "1. canSend() legality check\\n2. enqueue() to Priority FIFO\\n3. drain() + Rate Limit check\\n4. ALLOCATE SEQNUM (Commit!)\\n5. encode() to wire buffer\\n6. journal.append() & write()", 
             fc="#1e293b", ec="#f59e0b", lw=2.0, title_color="#f59e0b", sub_color="#f8fafc", align="top_left", fontsize=10.5, sub_fontsize=8.5)

    plt.tight_layout()
    plt.savefig(output_path, dpi=300, bbox_inches="tight", facecolor=fig.get_facecolor())
    plt.close(fig)
    print(f"Diagram saved to {output_path}")

if __name__ == "__main__":
    generate_whiteboard_diagram()
