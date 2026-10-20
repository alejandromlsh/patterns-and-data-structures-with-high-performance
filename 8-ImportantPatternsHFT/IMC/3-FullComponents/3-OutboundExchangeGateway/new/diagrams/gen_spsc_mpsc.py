import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import FancyBboxPatch, FancyArrowPatch, Rectangle

OUT = "/home/user/workspace/outbound_gateway/diagrams"

def box(ax, x, y, w, h, text, fc="#eef2ff", ec="#3949ab", fontsize=10, weight="normal"):
    p = FancyBboxPatch((x, y), w, h, boxstyle="round,pad=0.02,rounding_size=0.05",
                        linewidth=1.6, edgecolor=ec, facecolor=fc, zorder=2)
    ax.add_patch(p)
    ax.text(x + w / 2, y + h / 2, text, ha="center", va="center", fontsize=fontsize, weight=weight, zorder=3)

def arrow(ax, a, b, color="#333", lw=1.6, cs="arc3,rad=0"):
    ax.add_patch(FancyArrowPatch(a, b, arrowstyle="-|>", mutation_scale=13, color=color, lw=lw,
                                  connectionstyle=cs, zorder=3))

fig, axes = plt.subplots(1, 2, figsize=(15, 7.5))

# ============================ LEFT: SPSC ============================
ax = axes[0]
ax.set_xlim(0, 10); ax.set_ylim(0, 10); ax.axis("off")
ax.set_title("SPSC ring: one writer to head_,\none writer to tail_ — never both", fontsize=12, weight="bold")

box(ax, 0.5, 7.8, 3.2, 1.0, "Producer thread\n(only writes head_)", fc="#fff3e0", ec="#e65100")
box(ax, 6.3, 7.8, 3.2, 1.0, "Consumer thread\n(only writes tail_)", fc="#e1f5fe", ec="#0277bd")

# ring cells
n = 8
cell_w = 0.95
start_x = 1.0
y0 = 4.4
for i in range(n):
    fc = "#c8e6c9" if i in (2, 3, 4) else "#f5f5f5"
    ax.add_patch(Rectangle((start_x + i * cell_w, y0), cell_w * 0.9, 1.3, facecolor=fc,
                            edgecolor="#555", linewidth=1.3, zorder=2))
    ax.text(start_x + i * cell_w + cell_w * 0.45, y0 + 0.65, str(i), ha="center", va="center", fontsize=9)

ax.annotate("tail_ = 2\n(consumer reads from here)", xy=(start_x + 2 * cell_w + cell_w * 0.45, y0),
            xytext=(start_x + 2 * cell_w + cell_w * 0.45, y0 - 1.6),
            ha="center", fontsize=9, color="#0277bd",
            arrowprops=dict(arrowstyle="-|>", color="#0277bd", lw=1.6))
ax.annotate("head_ = 5\n(producer writes here next)", xy=(start_x + 5 * cell_w, y0 + 1.3),
            xytext=(start_x + 5 * cell_w - 0.3, y0 + 2.7),
            ha="center", fontsize=9, color="#e65100",
            arrowprops=dict(arrowstyle="-|>", color="#e65100", lw=1.6))

arrow(ax, (2.1, 7.8), (start_x + 5 * cell_w, y0 + 1.3), color="#e65100", cs="arc3,rad=-0.15")
arrow(ax, (7.9, 7.8), (start_x + 2 * cell_w + cell_w*0.45, y0 + 1.3), color="#0277bd", cs="arc3,rad=0.15")

ax.text(5, 1.5,
        "Why this is safe wait-free (no CAS needed):\n"
        "head_ is written by exactly one thread; tail_ is written by exactly one (different) thread.\n"
        "Each side only ever READS the other's index (with acquire) to check space/data.\n"
        "There is never a race to decide \"who gets slot N\" — only one thread could ever want it.",
        ha="center", fontsize=9.3, color="#1b1b1b",
        bbox=dict(boxstyle="round,pad=0.4", fc="#fffde7", ec="#f9a825"))

# ============================ RIGHT: MPSC ============================
ax = axes[1]
ax.set_xlim(0, 10); ax.set_ylim(0, 10); ax.axis("off")
ax.set_title("MPSC ring: MANY writers race for the\nsame head_ — this needs a CAS loop", fontsize=12, weight="bold")

box(ax, 0.2, 8.3, 2.0, 0.75, "Thread A\ntry_push()", fc="#fff3e0", ec="#e65100", fontsize=8.7)
box(ax, 2.5, 8.3, 2.0, 0.75, "Thread B\ntry_push()", fc="#fff3e0", ec="#e65100", fontsize=8.7)
box(ax, 4.8, 8.3, 2.0, 0.75, "Thread C\ntry_push()", fc="#fff3e0", ec="#e65100", fontsize=8.7)
box(ax, 7.4, 8.3, 2.2, 0.75, "Consumer\ntry_pop() (1 thread)", fc="#e1f5fe", ec="#0277bd", fontsize=8.3)

ax.text(5, 7.55, "All three threads read enqueue_pos_ = 5 at the same instant", fontsize=9, ha="center", color="#b71c1c", style="italic")

for i in range(n):
    fc = "#c8e6c9" if i == 5 else "#f5f5f5"
    ax.add_patch(Rectangle((start_x + i * cell_w, y0), cell_w * 0.9, 1.3, facecolor=fc,
                            edgecolor="#555", linewidth=1.3, zorder=2))
    ax.text(start_x + i * cell_w + cell_w * 0.45, y0 + 1.0, str(i), ha="center", va="center", fontsize=9)
    ax.text(start_x + i * cell_w + cell_w * 0.45, y0 + 0.35, f"seq={i}", ha="center", va="center", fontsize=6.3, color="#555")

for x0 in (1.2, 3.5, 5.8):
    arrow(ax, (x0, 8.3), (start_x + 5 * cell_w + 0.4, y0 + 1.3), color="#e65100", cs="arc3,rad=-0.1", lw=1.3)

ax.text(5, 3.4,
        "Only ONE of A/B/C may win slot 5:\n"
        "1. Each reads cell[5].sequence and compares it to its candidate pos (5).\n"
        "2. If equal, it attempts compare_exchange(enqueue_pos_, 5 -> 6).\n"
        "3. Exactly one CAS succeeds; the losers reload enqueue_pos_ and retry with pos=6.\n"
        "4. The winner writes data, THEN publishes by storing sequence = pos+1 (release).\n"
        "5. The consumer only advances past a cell once it sees that publish — never a half-written cell.",
        ha="center", fontsize=8.7, color="#1b1b1b",
        bbox=dict(boxstyle="round,pad=0.4", fc="#ffebee", ec="#b71c1c"))

ax.text(9.5, y0 - 0.5, "->", ha="center", fontsize=1)  # spacer
arrow(ax, (8.5, 8.3), (8.5, y0 + 1.5), color="#0277bd", cs="arc3,rad=0.1", lw=1.4)

plt.tight_layout()
plt.savefig(f"{OUT}/02_spsc_vs_mpsc.png", dpi=150, bbox_inches="tight")
plt.close(fig)
print("saved 02_spsc_vs_mpsc.png")
