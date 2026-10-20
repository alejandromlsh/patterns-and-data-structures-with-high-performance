import matplotlib
matplotlib.use("Agg")

import matplotlib.pyplot as plt
from matplotlib.patches import FancyBboxPatch


BG = "#0b1020"
WHITE = "#f8fafc"
MUTED = "#cbd5e1"

ENGINE = "#0ea5e9"
BID = "#10b981"
ASK = "#f59e0b"
INPUT = "#8b5cf6"
OUTPUT = "#f43f5e"

BOX_FILL = "#172033"
INNER_FILL = "#1d2a42"


def box(ax, x, y, w, h, title, lines, color, title_size=10, text_size=8):
    outer = FancyBboxPatch(
        (x, y),
        w,
        h,
        boxstyle="round,pad=0.01,rounding_size=0.015",
        linewidth=2,
        edgecolor=color,
        facecolor=BOX_FILL,
    )
    ax.add_patch(outer)

    title_h = 0.11 * h
    header = FancyBboxPatch(
        (x, y + h - title_h),
        w,
        title_h,
        boxstyle="round,pad=0.01,rounding_size=0.015",
        linewidth=0,
        facecolor=color,
    )
    ax.add_patch(header)

    ax.text(
        x + w / 2,
        y + h - title_h / 2,
        title,
        ha="center",
        va="center",
        color=BG,
        fontsize=title_size,
        fontweight="bold",
    )

    body = "\n".join(lines)
    ax.text(
        x + 0.018,
        y + h - title_h - 0.025,
        body,
        ha="left",
        va="top",
        color=WHITE,
        fontsize=text_size,
        linespacing=1.45,
        family="monospace",
    )


def group(ax, x, y, w, h, label, color):
    patch = FancyBboxPatch(
        (x, y),
        w,
        h,
        boxstyle="round,pad=0.012,rounding_size=0.02",
        linewidth=2.2,
        linestyle="-",
        edgecolor=color,
        facecolor="none",
    )
    ax.add_patch(patch)

    ax.text(
        x + 0.02,
        y + h + 0.015,
        label,
        ha="left",
        va="bottom",
        color=color,
        fontsize=11,
        fontweight="bold",
    )


def arrow(ax, x1, y1, x2, y2, label="", color="#94a3b8", dashed=False):
    style = "--" if dashed else "-"

    ax.annotate(
        "",
        xy=(x2, y2),
        xytext=(x1, y1),
        arrowprops={
            "arrowstyle": "->",
            "color": color,
            "lw": 1.8,
            "linestyle": style,
        },
    )

    if label:
        ax.text(
            (x1 + x2) / 2,
            (y1 + y2) / 2 + 0.02,
            label,
            ha="center",
            va="bottom",
            color=WHITE,
            fontsize=8,
        )


def generate_diagram(output_path="matching_engine_class_design.png"):
    fig, ax = plt.subplots(figsize=(18, 10))
    fig.patch.set_facecolor(BG)
    ax.set_facecolor(BG)

    ax.set_xlim(0, 1)
    ax.set_ylim(0, 1)
    ax.axis("off")

    ax.text(
        0.5,
        0.965,
        "MATCHING ENGINE — INTERVIEW IMPLEMENTATION CLASS DESIGN",
        ha="center",
        va="center",
        color=WHITE,
        fontsize=16,
        fontweight="bold",
    )

    ax.text(
        0.5,
        0.93,
        "Solid arrows = C++ containment / ownership. Dashed arrows = call or data flow.",
        ha="center",
        va="center",
        color=MUTED,
        fontsize=10,
    )

    # Input group
    group(ax, 0.03, 0.60, 0.17, 0.23, "INPUT VALUES — not retained", INPUT)

    box(
        ax, 0.05, 0.66, 0.13, 0.12,
        "NewOrder",
        [
            "id: OrderId",
            "client: ClientId",
            "side: Side",
            "price: Price",
            "quantity: Quantity",
        ],
        INPUT,
    )

    box(
        ax, 0.05, 0.615, 0.13, 0.035,
        "Cancel",
        [
            "id, client",
        ],
        INPUT,
        title_size=8,
        text_size=7,
    )

    # Main engine group
    group(
        ax,
        0.25,
        0.12,
        0.53,
        0.71,
        "MatchingEngine — owned by ONE matching thread",
        ENGINE,
    )

    box(
        ax, 0.43, 0.68, 0.18, 0.10,
        "MatchingEngine",
        [
            "bids_: BookSide",
            "asks_: BookSide",
            "sink_: EventSink&",
            "",
            "on_new_order()",
            "on_cancel()",
        ],
        ENGINE,
    )

    # Bid side
    group(ax, 0.28, 0.18, 0.21, 0.42, "bids_ : BookSide [Buy]", BID)

    box(
        ax, 0.30, 0.47, 0.17, 0.09,
        "BookSide",
        [
            "levels_: price ladder",
            "best price = highest",
            "",
            "rest()",
            "fill_best()",
            "find() / erase()",
        ],
        BID,
    )

    box(
        ax, 0.30, 0.34, 0.17, 0.08,
        "Bid price ladder",
        [
            "map<Price, PriceLevel>",
            "descending prices",
            "begin() = best bid",
        ],
        BID,
    )

    box(
        ax, 0.30, 0.22, 0.17, 0.075,
        "PriceLevel",
        [
            "vector<RestingOrder>",
            "total quantity",
            "front = oldest",
        ],
        BID,
    )

    # Ask side
    group(ax, 0.54, 0.18, 0.21, 0.42, "asks_ : BookSide [Sell]", ASK)

    box(
        ax, 0.56, 0.47, 0.17, 0.09,
        "BookSide",
        [
            "levels_: price ladder",
            "best price = lowest",
            "",
            "rest()",
            "fill_best()",
            "find() / erase()",
        ],
        ASK,
    )

    box(
        ax, 0.56, 0.34, 0.17, 0.08,
        "Ask price ladder",
        [
            "map<Price, PriceLevel>",
            "ascending prices",
            "begin() = best ask",
        ],
        ASK,
    )

    box(
        ax, 0.56, 0.22, 0.17, 0.075,
        "PriceLevel",
        [
            "vector<RestingOrder>",
            "total quantity",
            "front = oldest",
        ],
        ASK,
    )

    # Output group
    group(ax, 0.82, 0.44, 0.15, 0.28, "OUTPUT — not owned", OUTPUT)

    box(
        ax, 0.84, 0.58, 0.11, 0.095,
        "EventSink",
        [
            "on_trade()",
            "on_reject()",
            "on_cancel()",
        ],
        OUTPUT,
    )

    box(
        ax, 0.84, 0.47, 0.11, 0.07,
        "RecordingSink",
        [
            "test double",
            "vectors of events",
        ],
        OUTPUT,
    )

    # Containment arrows inside the engine.
    arrow(ax, 0.48, 0.68, 0.385, 0.56, "owns", ENGINE)
    arrow(ax, 0.56, 0.68, 0.645, 0.56, "owns", ENGINE)

    arrow(ax, 0.385, 0.47, 0.385, 0.42, "owns", BID)
    arrow(ax, 0.385, 0.34, 0.385, 0.295, "one level per price", BID)

    arrow(ax, 0.645, 0.47, 0.645, 0.42, "owns", ASK)
    arrow(ax, 0.645, 0.34, 0.645, 0.295, "one level per price", ASK)

    # Input/output flow.
    arrow(ax, 0.18, 0.72, 0.43, 0.73, "on_new_order()", INPUT, dashed=True)
    arrow(ax, 0.18, 0.635, 0.43, 0.705, "on_cancel()", INPUT, dashed=True)
    arrow(ax, 0.61, 0.73, 0.84, 0.63, "publishes", OUTPUT, dashed=True)
    arrow(ax, 0.895, 0.58, 0.895, 0.54, "implemented by", OUTPUT, dashed=True)

    # Legend
    ax.text(
        0.03,
        0.06,
        "Scope boundary: gateway sockets, MPSC ingress queue, persistence, and market-data multicast "
        "are external to this interview implementation.",
        ha="left",
        va="center",
        color=MUTED,
        fontsize=10,
    )

    plt.savefig(
        output_path,
        dpi=220,
        bbox_inches="tight",
        facecolor=fig.get_facecolor(),
    )
    plt.close(fig)

    print(f"Diagram saved to {output_path}")


if __name__ == "__main__":
    generate_diagram()