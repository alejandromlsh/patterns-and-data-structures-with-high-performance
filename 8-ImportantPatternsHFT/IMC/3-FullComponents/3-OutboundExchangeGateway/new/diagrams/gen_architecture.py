import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import FancyBboxPatch, FancyArrowPatch, Circle

OUT = "/home/user/workspace/outbound_gateway/diagrams"

def box(ax, x, y, w, h, text, fc="#eef2ff", ec="#3949ab", fontsize=10, weight="normal", zorder=2):
    patch = FancyBboxPatch((x, y), w, h,
                            boxstyle="round,pad=0.02,rounding_size=0.06",
                            linewidth=1.8, edgecolor=ec, facecolor=fc, zorder=zorder)
    ax.add_patch(patch)
    ax.text(x + w / 2, y + h / 2, text, ha="center", va="center",
            fontsize=fontsize, weight=weight, zorder=zorder + 1)
    return patch

def arrow(ax, xy_from, xy_to, color="#263238", lw=2.0, cs="arc3,rad=0.0"):
    a = FancyArrowPatch(xy_from, xy_to, arrowstyle="-|>", mutation_scale=14,
                         color=color, lw=lw, connectionstyle=cs, zorder=3)
    ax.add_patch(a)

def step_marker(ax, xy, n, color="#1b5e20"):
    """Small numbered circle placed at a specific point along an arrow,
    away from any box/text, so the meaning lives in the legend instead
    of inline text crowding the diagram itself."""
    c = Circle(xy, 0.19, facecolor=color, edgecolor="white", linewidth=1.3, zorder=6)
    ax.add_patch(c)
    ax.text(xy[0], xy[1], str(n), ha="center", va="center", fontsize=8.5,
            weight="bold", color="white", zorder=7)

# ===========================================================================
# Diagram 1: Overall architecture (thread + component ownership map)
# ===========================================================================
fig, ax = plt.subplots(figsize=(19, 13))
ax.set_xlim(0, 22)
ax.set_ylim(0, 13)
ax.axis("off")
ax.set_title("Outbound Exchange Gateway — Thread & Component Ownership", fontsize=17, weight="bold", pad=16)

# ---- Producer threads (left) ----
ax.text(1.7, 11.3, "Producer threads (many)", ha="center", fontsize=11, weight="bold", color="#e65100")
box(ax, 0.3, 10.15, 2.8, 0.85, "Strategy thread A\nsubmit()", fc="#fff3e0", ec="#e65100")
box(ax, 0.3, 9.0, 2.8, 0.85, "OMS thread B\nsubmit()", fc="#fff3e0", ec="#e65100")
box(ax, 0.3, 7.85, 2.8, 0.85, "Risk thread C\nsubmit()", fc="#fff3e0", ec="#e65100")

box(ax, 3.6, 8.3, 2.9, 2.3, "Command Ingress\nMpscBoundedRing<OrderCommand>\n\nmany producers -> ONE consumer\nlock-free, no allocation", fc="#e8f5e9", ec="#2e7d32", fontsize=9.3)
for y in (10.55, 9.4, 8.25):
    arrow(ax, (3.1, y), (3.6, 9.45))

# ---- Session owner container ----
sx, sy, sw, sh = 9.4, 0.4, 11.6, 12.0
ax.add_patch(FancyBboxPatch((sx, sy), sw, sh, boxstyle="round,pad=0.03,rounding_size=0.08",
             linewidth=2.6, edgecolor="#1a237e", facecolor="#f7f7fc", zorder=1))
ax.text(sx + sw / 2, sy + sh - 0.4, "ExchangeSession — SINGLE OWNER THREAD",
        ha="center", va="center", fontsize=13.5, weight="bold")
ax.text(sx + sw / 2, sy + sh - 0.78, "(runs onTimer / onInbound; owns every box below — no locks needed inside)",
        ha="center", va="center", fontsize=9.2, style="italic", color="#444")

# Control-plane row
box(ax, 9.75, 10.15, 5.2, 0.95, "OrderStateStore\n(per-order legality + status)", fc="#ede7f6", ec="#4527a0", fontsize=10)
box(ax, 15.35, 10.15, 5.25, 0.95, "SessionStateMachine\n(connectivity lifecycle)", fc="#ede7f6", ec="#4527a0", fontsize=10)
box(ax, 9.75, 8.95, 5.2, 0.95, "SequenceNumberManager\n(outbound / inbound counters)", fc="#ede7f6", ec="#4527a0", fontsize=10)
box(ax, 15.35, 8.95, 5.25, 0.95, "HeartbeatController\n(liveness only)", fc="#ede7f6", ec="#4527a0", fontsize=10)

# OutboundScheduler cluster
schx, schy, schw, schh = 9.75, 4.55, 10.85, 4.05
ax.add_patch(FancyBboxPatch((schx, schy), schw, schh, boxstyle="round,pad=0.02,rounding_size=0.06",
             linewidth=2.2, edgecolor="#00695c", facecolor="#e0f2f1", zorder=1))
ax.text(schx + schw / 2, schy + schh - 0.35, "OutboundScheduler", ha="center", fontsize=13, weight="bold")
box(ax, 10.05, 6.35, 4.9, 1.15, "Priority lanes:\n5x FixedFifo<PendingCommand>\n(Emergency..Session)", fc="#ffffff", ec="#00695c", fontsize=9.4)
box(ax, 15.35, 6.35, 4.9, 1.15, "CoalescingIndex\n(replace/cancel dedup)", fc="#ffffff", ec="#00695c", fontsize=9.8)
box(ax, 10.05, 4.95, 4.9, 1.15, "HierarchicalRatePolicy\n(TokenBucket per level)", fc="#ffffff", ec="#00695c", fontsize=9.8)
box(ax, 15.35, 4.95, 4.9, 1.15, "BackpressurePolicy\n(accept/coalesce/reject/escalate)", fc="#ffffff", ec="#00695c", fontsize=9.4)

box(ax, 9.75, 3.15, 5.2, 0.95, "MessageEncoder\n(domain -> wire bytes)", fc="#fce4ec", ec="#ad1457", fontsize=10)
box(ax, 15.35, 3.15, 5.25, 0.95, "OutboundJournal\n(durable append-only log)", fc="#fce4ec", ec="#ad1457", fontsize=10)
box(ax, 9.75, 1.85, 10.85, 0.95, "ITransportWriter — socket write path (handles partial writes)", fc="#e3f2fd", ec="#01579b", fontsize=10.5)

box(ax, 20.55, 1.75, 1.35, 1.15, "Exchange", fc="#212121", ec="#000000", fontsize=9.5)
ax.texts[-1].set_color("white")

# ---- Hot-path arrows (bold, the "happy path" of one NewOrder), numbered ----
arrow(ax, (6.5, 9.6), (9.75, 10.6), lw=2.4, color="#1b5e20")
step_marker(ax, (8.1, 10.05), 1, "#1b5e20")

arrow(ax, (11.35, 10.15), (11.35, 9.9), lw=1.8, color="#4527a0")
step_marker(ax, (11.35, 10.02), 2, "#4527a0")

arrow(ax, (10.5, 10.15), (10.5, 8.7), lw=2.4, color="#1b5e20", cs="arc3,rad=0.15")
step_marker(ax, (9.95, 9.4), 3, "#1b5e20")

arrow(ax, (12.5, 6.35), (12.5, 6.1), lw=2.2, color="#00695c")
step_marker(ax, (13.4, 6.22), 4, "#00695c")

arrow(ax, (15.0, 6.9), (15.35, 6.9), lw=1.6, color="#00695c")
arrow(ax, (15.0, 5.55), (15.35, 5.55), lw=1.6, color="#00695c")

arrow(ax, (12.5, 4.95), (11.0, 4.1), lw=2.4, color="#1b5e20")
step_marker(ax, (12.3, 4.82), 5, "#1b5e20")
step_marker(ax, (11.15, 4.15), 6, "#4527a0")

arrow(ax, (15.0, 3.6), (15.35, 3.6), lw=2.2, color="#ad1457")
step_marker(ax, (15.17, 3.6), 7, "#ad1457")

arrow(ax, (17.95, 3.15), (17.95, 2.8), lw=2.2, color="#ad1457")

arrow(ax, (17.95, 1.85), (14.95, 2.35), lw=1.6, color="#01579b", cs="arc3,rad=0.15")

arrow(ax, (20.65, 2.32), (20.55, 2.32), lw=2.6, color="#0d47a1")

# Legend for numbered steps (this replaces cramped inline labels)
lx, ly, lw_, lh_ = 0.3, 2.9, 6.9, 5.1
ax.add_patch(FancyBboxPatch((lx, ly), lw_, lh_, boxstyle="round,pad=0.03,rounding_size=0.08",
             linewidth=1.6, edgecolor="#555", facecolor="#fffef7", zorder=5))
ax.text(lx + lw_ / 2, ly + lh_ - 0.4, "Hot path — one NewOrder, step by step", fontsize=11, weight="bold", ha="center", zorder=6)
legend_items = [
    (1, "#1b5e20", "canSend()?  (OrderStateStore checks legality)"),
    (2, "#4527a0", "if legal: onAcceptedLocally()  (record created)"),
    (3, "#1b5e20", "scheduler_.enqueue(command)"),
    (4, "#00695c", "drain(): pop eligible command from priority lane"),
    (5, "#1b5e20", "rate_policy_.tryAcquire() passed -> sendCommand()"),
    (6, "#4527a0", "sequences_.allocateOutbound()  <- COMMIT POINT"),
    (7, "#ad1457", "encode() + journal_.appendOutbound()"),
]
yy = ly + lh_ - 1.0
for n, col, text in legend_items:
    step_marker(ax, (lx + 0.45, yy), n, col)
    ax.text(lx + 0.9, yy, text, fontsize=9.6, va="center", ha="left", zorder=6)
    yy -= 0.62
ax.text(lx + lw_ / 2, yy - 0.22, "then: ITransportWriter.enqueue() -> bytes leave the process -> Exchange\n(gate: canSendApplicationTraffic() must be Active before step 4)",
        fontsize=8.8, ha="center", style="italic", color="#012a4a", weight="bold", zorder=6)

# ---- Inbound path (bottom) ----
box(ax, 0.3, 0.55, 3.1, 0.95, "Socket reader thread\n(decode inbound bytes)", fc="#e1f5fe", ec="#0277bd", fontsize=9.6)
box(ax, 3.75, 0.55, 3.1, 0.95, "Inbound Events\nSpscBoundedRing<InboundEvent>", fc="#e8f5e9", ec="#2e7d32", fontsize=9.3)
arrow(ax, (3.4, 1.02), (3.75, 1.02))
arrow(ax, (6.85, 1.3), (9.75, 8.9), lw=2.2, color="#0277bd", cs="arc3,rad=0.28")
step_marker(ax, (7.75, 4.7), "I", "#0277bd")

ax.text(7.3, 2.1, "Step I — onInbound():\nSequenceNumberManager.observeInbound()\n+ SessionStateMachine.onEvent()\n+ OrderStateStore.onExchangeAck/\n  onExecution/...",
        fontsize=8.6, ha="left", va="center", color="white", weight="bold", style="italic",
        bbox=dict(boxstyle="round,pad=0.3", fc="#01579b", ec="#012a4a", alpha=0.97), zorder=4)

arrow(ax, (21.2, 1.75), (21.2, 0.15), lw=2.2, color="#0d47a1")
ax.annotate("", xy=(1.85, 0.55), xytext=(21.2, 0.15),
            arrowprops=dict(arrowstyle="-|>", color="#0d47a1", lw=2.2, connectionstyle="arc3,rad=0.05"))
ax.text(11.3, 0.05, "exchange acks / rejects / fills / cancel-confirms / session messages",
        ha="center", fontsize=9.6, style="italic", color="#08306b", weight="bold")

plt.tight_layout()
plt.savefig(f"{OUT}/01_overall_architecture.png", dpi=150, bbox_inches="tight")
plt.close(fig)
print("saved 01_overall_architecture.png")
