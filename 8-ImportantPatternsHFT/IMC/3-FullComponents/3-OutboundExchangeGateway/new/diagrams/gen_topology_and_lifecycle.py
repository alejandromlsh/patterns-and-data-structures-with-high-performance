import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import FancyBboxPatch, FancyArrowPatch

OUT = "/home/user/workspace/outbound_gateway/diagrams"

def box(ax, x, y, w, h, text, fc="#eef2ff", ec="#3949ab", fontsize=9.5, weight="normal"):
    p = FancyBboxPatch((x, y), w, h, boxstyle="round,pad=0.02,rounding_size=0.05",
                        linewidth=1.6, edgecolor=ec, facecolor=fc, zorder=2)
    ax.add_patch(p)
    ax.text(x + w / 2, y + h / 2, text, ha="center", va="center", fontsize=fontsize, weight=weight, zorder=3)

def arrow(ax, a, b, color="#333", lw=1.6, cs="arc3,rad=0"):
    ax.add_patch(FancyArrowPatch(a, b, arrowstyle="-|>", mutation_scale=13, color=color, lw=lw,
                                  connectionstyle=cs, zorder=3))

# ===========================================================================
# Diagram 3: two viable ingress topologies (single MPSC vs N-SPSC fan-in)
# ===========================================================================
fig, axes = plt.subplots(1, 2, figsize=(15, 6.5))

ax = axes[0]
ax.set_xlim(0, 10); ax.set_ylim(0, 10); ax.axis("off")
ax.set_title("Option A — one shared MPSC ring", fontsize=12.5, weight="bold")
for i, y in enumerate((7.6, 6.2, 4.8)):
    box(ax, 0.3, y, 2.6, 1.0, f"Producer {chr(65+i)}", fc="#fff3e0", ec="#e65100", fontsize=9.5)
box(ax, 4.2, 5.5, 2.8, 2.4, "MpscBoundedRing\n(1 ring, CAS on push)", fc="#e8f5e9", ec="#2e7d32", fontsize=9.5)
box(ax, 7.6, 6.3, 2.1, 0.9, "Session\nthread", fc="#e1f5fe", ec="#0277bd")
for y in (8.1, 6.7, 5.3):
    arrow(ax, (2.9, y), (4.2, 6.7))
arrow(ax, (7.0, 6.75), (7.6, 6.75))
ax.text(5, 2.5,
        "+ one implementation, reused everywhere\n"
        "- every push does a CAS retry loop, even under light load\n"
        "- cache line for enqueue_pos_ is contended by every producer",
        fontsize=9.3, ha="center",
        bbox=dict(boxstyle="round,pad=0.35", fc="#fff8e1", ec="#f9a825"))

ax = axes[1]
ax.set_xlim(0, 10); ax.set_ylim(0, 10); ax.axis("off")
ax.set_title("Option B — one SPSC ring per producer,\nsession round-robins across them", fontsize=12, weight="bold")
for i, y in enumerate((7.6, 6.2, 4.8)):
    box(ax, 0.3, y, 2.2, 1.0, f"Producer {chr(65+i)}", fc="#fff3e0", ec="#e65100", fontsize=9.3)
    box(ax, 2.9, y, 2.5, 1.0, "own\nSpscBoundedRing", fc="#e8f5e9", ec="#2e7d32", fontsize=8.7)
    arrow(ax, (2.5, y + 0.5), (2.9, y + 0.5))
box(ax, 6.1, 6.3, 2.9, 1.0, "Session thread:\nfor each ring, try_pop()", fc="#e1f5fe", ec="#0277bd", fontsize=8.8)
for y in (8.1, 6.7, 5.3):
    arrow(ax, (5.4, y), (6.1, 6.8), color="#0277bd", cs="arc3,rad=-0.05")
ax.text(5, 2.5,
        "+ every push/pop pair is the plain SPSC algorithm you already know\n"
        "+ no CAS anywhere, no contended cache line\n"
        "- session must poll N rings instead of 1 (fine for small, fixed N)\n"
        "- fairness across producers must be handled explicitly (round-robin)",
        fontsize=9.3, ha="center",
        bbox=dict(boxstyle="round,pad=0.35", fc="#e8f5e9", ec="#2e7d32"))

plt.tight_layout()
plt.savefig(f"{OUT}/03_ingress_topology_options.png", dpi=150, bbox_inches="tight")
plt.close(fig)
print("saved 03_ingress_topology_options.png")

# ===========================================================================
# Diagram 4: order command lifecycle / commit point for sequence allocation
# ===========================================================================
fig, ax = plt.subplots(figsize=(16, 5.2))
ax.set_xlim(0, 16); ax.set_ylim(0, 6); ax.axis("off")
ax.set_title("One NewOrder's journey — where each check happens, and where it can still be dropped",
             fontsize=13, weight="bold", pad=14)

stages = [
    ("submit()", "Producer thread\npushes into\nMpscBoundedRing", "#fff3e0", "#e65100"),
    ("canSend()", "OrderStateStore:\nis this order id\nknown/legal?", "#ede7f6", "#4527a0"),
    ("enqueue()", "OutboundScheduler:\npriority lane +\nbackpressure check", "#e0f2f1", "#00695c"),
    ("tryAcquire()", "HierarchicalRatePolicy:\nall token buckets\nhave capacity?", "#e0f2f1", "#00695c"),
    ("COMMIT", "allocateOutbound()\n+ encode()\n+ journal", "#ffebee", "#c62828"),
    ("transport", "ITransportWriter\n.enqueue()", "#e3f2fd", "#01579b"),
    ("exchange", "bytes leave\nthe process", "#212121", "#000000"),
]
n = len(stages)
w, h, gap = 1.9, 1.6, 0.35
total = n * w + (n - 1) * gap
x0 = (16 - total) / 2
y0 = 2.6
xs = []
for i, (title, body, fc, ec) in enumerate(stages):
    x = x0 + i * (w + gap)
    xs.append(x)
    fontcol = "black"
    b = FancyBboxPatch((x, y0), w, h, boxstyle="round,pad=0.02,rounding_size=0.06",
                        linewidth=2.2 if title == "COMMIT" else 1.5, edgecolor=ec, facecolor=fc, zorder=2)
    ax.add_patch(b)
    if title == "exchange":
        fontcol = "white"
    ax.text(x + w / 2, y0 + h - 0.28, title, ha="center", fontsize=10.5, weight="bold", color=fontcol, zorder=3)
    ax.text(x + w / 2, y0 + h / 2 - 0.15, body, ha="center", va="center", fontsize=7.8, color=fontcol, zorder=3)
    if i > 0:
        arrow(ax, (xs[i-1] + w, y0 + h / 2), (x, y0 + h / 2), lw=1.8)

# Annotate: can be dropped before commit
ax.annotate("Before this point, the command can still be REJECTED,\nTHROTTLED (requeued), or COALESCED away — no sequence spent",
            xy=(xs[3] + w, y0 + h), xytext=(xs[1] - 0.3, y0 + h + 1.5),
            fontsize=9.3, color="#4527a0", ha="left",
            arrowprops=dict(arrowstyle="-|>", color="#4527a0", lw=1.3, connectionstyle="arc3,rad=-0.15"))

ax.annotate("Sequence number is allocated exactly HERE —\nonce this happens, the sequence is spent whether\nor not the transport actually gets it out",
            xy=(xs[4] + w / 2, y0), xytext=(xs[4] - 0.6, y0 - 1.7),
            fontsize=9.3, color="#c62828", ha="left",
            arrowprops=dict(arrowstyle="-|>", color="#c62828", lw=1.5))

plt.tight_layout()
plt.savefig(f"{OUT}/04_order_lifecycle_commit_point.png", dpi=155, bbox_inches="tight")
plt.close(fig)
print("saved 04_order_lifecycle_commit_point.png")
