#!/usr/bin/env python3
"""Generate the architecture diagrams for the market_data_feed project.

WHY THIS SCRIPT EXISTS
    Diagrams that only exist as PNGs rot: nobody can fix a typo or move a box.
    Keeping the source here means the pictures are reviewable, diffable, and
    regenerable, which matters when the design changes during study.

WHY MATPLOTLIB AND NOT GRAPHVIZ
    No `dot` binary is available in this environment, and adding a system
    dependency for seven static figures is not worth it. Matplotlib is already
    present, draws deterministically, and every coordinate here is explicit, so
    the layout never shifts between runs.

USAGE
    python3 docs/diagrams/generate_diagrams.py [--outdir docs/diagrams/png]

OUTPUT (7 PNGs)
    01_end_to_end_architecture.png     the whole inbound segment and its boundary
    02_udp_live_tcp_recovery.png       the two transports and their different jobs
    03_packet_to_book_lifecycle.png    one datagram, every step it passes through
    04_gap_recovery_state_machine.png  the feed state machine and its transitions
    05_l3_data_model.png               how the L3 book is laid out in memory
    06_threading_ownership.png         who owns what and what crosses a boundary
    07_reference_vs_production.png     what is implemented vs documented evolutions
"""

from __future__ import annotations

import argparse
import os

import matplotlib

matplotlib.use("Agg")  # deterministic, headless rendering

import matplotlib.patches as patches
import matplotlib.pyplot as plt
from matplotlib.lines import Line2D

# ---------------------------------------------------------------------------
# Shared style. One palette, one font stack, one set of sizes: consistency
# across the seven figures is what makes them readable as a set.
# ---------------------------------------------------------------------------
INK = "#12202e"
MUTED = "#5b6b7c"
EDGE = "#2f4a63"
BG = "#ffffff"

BLUE = "#dce9f6"      # transport / input
TEAL = "#d5ecea"      # protocol / decode
AMBER = "#fbeacd"     # sequencing / control
GREEN = "#dcecd8"     # book / state
LILAC = "#e5e0f2"     # publication / output
GREY = "#e9edf1"      # out of scope / not implemented
RED = "#f8dcdc"       # error / halted

TITLE_SIZE = 15
SUB_SIZE = 9.5
BOX_TITLE = 10
BOX_BODY = 8.2
NOTE_SIZE = 8.0

plt.rcParams.update(
    {
        "font.family": "DejaVu Sans",
        "figure.facecolor": BG,
        "savefig.facecolor": BG,
        "text.color": INK,
    }
)


_UPT = 100.0 / (8.5 * 72.0)  # axis units per typographic point; set by new_axes


def _lines_height(text: str, size: float, linespacing: float = 1.4) -> float:
    """Height of a text block in axis units.

    Text placement is computed rather than eyeballed: every box below is
    top-aligned from a known line height, which is what keeps a title from ever
    landing on top of its own body text when a figure is resized.
    """
    return len(text.split("\n")) * size * linespacing * _UPT


def new_axes(width: float, height: float, title: str, subtitle: str = ""):
    """A blank, unit-coordinate canvas with a title block."""
    global _UPT
    _UPT = 100.0 / (height * 72.0)
    fig, ax = plt.subplots(figsize=(width, height))
    ax.set_xlim(0, 100)
    ax.set_ylim(0, 100)
    ax.axis("off")
    ax.text(3, 96.5, title, fontsize=TITLE_SIZE, fontweight="bold", va="top")
    if subtitle:
        ax.text(3, 91.8, subtitle, fontsize=SUB_SIZE, color=MUTED, va="top")
    return fig, ax


def box(
    ax,
    x: float,
    y: float,
    w: float,
    h: float,
    title: str,
    body: str = "",
    fill: str = BLUE,
    dashed: bool = False,
    title_size: float = BOX_TITLE,
    body_size: float = BOX_BODY,
    name: str = "",
):
    """A rounded box with a bold title and optional smaller body text.

    Text is top-aligned using a computed line height, and the box reports (to
    stderr) if its content does not fit, so a layout regression is visible at
    generation time instead of in the exported PNG.
    """
    ax.add_patch(
        patches.FancyBboxPatch(
            (x, y),
            w,
            h,
            boxstyle="round,pad=0.6,rounding_size=1.6",
            linewidth=1.1,
            edgecolor=EDGE,
            facecolor=fill,
            linestyle="--" if dashed else "-",
            mutation_aspect=1.0,
        )
    )
    th = _lines_height(title, title_size) if title else 0.0
    bh = _lines_height(body, body_size, 1.45) if body else 0.0
    gap = 0.9 if (title and body) else 0.0
    total = th + gap + bh
    if total > h:
        print(f"  layout warning: content {total:.1f} > height {h:.1f} for "
              f"{name or title.splitlines()[0]!r}", flush=True)
    top = y + h - max((h - total) / 2.0, 0.4)
    if title:
        ax.text(x + w / 2, top, title, ha="center", va="top", fontsize=title_size,
                fontweight="bold", linespacing=1.4)
    if body:
        ax.text(x + w / 2, top - th - gap, body, ha="center", va="top",
                fontsize=body_size, color=MUTED, linespacing=1.45)


def arrow(ax, start, end, label: str = "", color: str = EDGE, dashed: bool = False,
          label_offset=(0.0, 1.6), rad: float = 0.0, label_size: float = NOTE_SIZE):
    ax.annotate(
        "",
        xy=end,
        xytext=start,
        arrowprops=dict(
            arrowstyle="-|>,head_width=0.28,head_length=0.6",
            color=color,
            linewidth=1.25,
            linestyle="--" if dashed else "-",
            connectionstyle=f"arc3,rad={rad}",
            shrinkA=1.5,
            shrinkB=1.5,
        ),
    )
    if label:
        mx = (start[0] + end[0]) / 2 + label_offset[0]
        my = (start[1] + end[1]) / 2 + label_offset[1]
        ax.text(mx, my, label, ha="center", va="center", fontsize=label_size,
                color=color, linespacing=1.35)


def note(ax, x: float, y: float, text: str, size: float = NOTE_SIZE, ha: str = "left"):
    ax.text(x, y, text, fontsize=size, color=MUTED, ha=ha, va="top", linespacing=1.5)


def legend(ax, entries, x: float = 3, y: float = 4.5, size: float = NOTE_SIZE):
    handles = [
        patches.Patch(facecolor=fill, edgecolor=EDGE, label=label) for label, fill in entries
    ]
    ax.legend(
        handles=handles,
        loc="lower left",
        bbox_to_anchor=(x / 100.0, y / 100.0),
        frameon=False,
        fontsize=size,
        ncol=len(entries),
        handlelength=1.2,
        handleheight=1.0,
        columnspacing=1.4,
    )


def save(fig, outdir: str, name: str) -> str:
    path = os.path.join(outdir, name)
    fig.savefig(path, dpi=170, bbox_inches="tight", pad_inches=0.25)
    plt.close(fig)
    return path


# ---------------------------------------------------------------------------
# 1. End-to-end architecture
# ---------------------------------------------------------------------------
def diagram_end_to_end(outdir: str) -> str:
    fig, ax = new_axes(
        15.0,
        8.4,
        "1. End-to-end inbound market-data architecture",
        "Exchange-published events in, normalized book state out. The matching engine is "
        "outside this system and stays there.",
    )

    lane_y = 58.0
    lane_h = 19.0
    widths = [13.5, 12.0, 12.5, 11.5, 13.5, 12.5]
    xs = []
    x = 3.0
    for w in widths:
        xs.append(x)
        x += w + 3.1

    stages = [
        ("Transport", "DatagramSource\nrecvmmsg batch\nno delivery or\norder guarantees", BLUE),
        ("Packet decode", "decode_packet\nmagic, version,\nlength, prescan", TEAL),
        ("Sequence check", "SequenceTracker\nin-order, duplicate,\ngap", AMBER),
        ("Message decode", "MessageCursor\nfixed-width BE ints\ninteger ticks", TEAL),
        ("Book state", "InstrumentMap +\nOrderBook (L3)\nnode pool, FIFO", GREEN),
        ("Publication", "TopOfBook, depth,\nBookUpdate\nby value only", LILAC),
    ]
    for (title, body, fill), bx, bw in zip(stages, xs, widths):
        box(ax, bx, lane_y, bw, lane_h, title, body, fill)
    for i in range(len(stages) - 1):
        arrow(
            ax,
            (xs[i] + widths[i] + 0.4, lane_y + lane_h / 2),
            (xs[i + 1] - 0.4, lane_y + lane_h / 2),
        )

    # Upstream and downstream context.
    box(ax, 3.0, 82.0, 24.0, 6.4, "Exchange multicast feed  (UDP A / B lines)", "", BLUE)
    arrow(ax, (10.0, 81.4), (10.0, lane_y + lane_h + 0.6))
    box(ax, 78.0, 82.0, 15.0, 6.4, "Consumers", "", LILAC)
    arrow(ax, (85.5, lane_y + lane_h + 0.6), (85.5, 81.4))

    # Control plane below the hot path.
    box(
        ax,
        3.0,
        33.0,
        30.0,
        17.0,
        "RecoveryController",
        "feed state machine\nhalts increments on an\nunreconciled gap\nbounded attempts + timeout",
        AMBER,
    )
    box(
        ax,
        37.0,
        33.0,
        27.0,
        17.0,
        "RecoverySource (TCP)",
        "snapshot + replay\nStreamFramer reassembles\na byte stream\nfake in tests",
        AMBER,
    )
    box(
        ax,
        68.0,
        33.0,
        29.0,
        17.0,
        "FeedMetrics",
        "packets, duplicates, gaps,\nmalformed, suppressed,\nbook errors, publications\naccounting identity",
        GREY,
    )

    arrow(ax, (17.0, 50.6), (17.0, lane_y - 0.6), "gap detected,\nincrements halted",
          label_offset=(-9.5, 0.0))
    arrow(ax, (48.0, 50.6), (48.0, lane_y - 0.6), "snapshot then replay,\nstitched at N",
          label_offset=(13.0, 0.0))
    arrow(ax, (82.0, lane_y - 0.6), (82.0, 50.6), "counted\nhere", dashed=True,
          label_offset=(-6.0, 0.0))

    # Out-of-scope boundary.
    ax.add_patch(
        patches.FancyBboxPatch(
            (3.0, 12.0),
            94.0,
            15.0,
            boxstyle="round,pad=0.6,rounding_size=1.6",
            linewidth=1.1,
            edgecolor="#96a4b2",
            facecolor=GREY,
            linestyle="--",
        )
    )
    ax.text(
        50.0,
        23.0,
        "OUT OF SCOPE  —  exchange-side and order-side components",
        ha="center",
        fontsize=BOX_TITLE,
        fontweight="bold",
    )
    ax.text(
        50.0,
        16.6,
        "Matching engine   ·   Order management   ·   Strategy   ·   Risk   ·   Outbound order gateway\n"
        "This project reconstructs the book the exchange publishes. It never decides which orders match.",
        ha="center",
        fontsize=BOX_BODY,
        color=MUTED,
        linespacing=1.5,
    )

    legend(
        ax,
        [
            ("transport", BLUE),
            ("protocol", TEAL),
            ("control", AMBER),
            ("book state", GREEN),
            ("publication", LILAC),
            ("out of scope", GREY),
        ],
        y=1.0,
    )
    return save(fig, outdir, "01_end_to_end_architecture.png")


# ---------------------------------------------------------------------------
# 2. UDP live path and TCP recovery path
# ---------------------------------------------------------------------------
def diagram_udp_tcp(outdir: str) -> str:
    fig, ax = new_axes(
        14.4,
        8.6,
        "2. Two transports, two different jobs",
        "UDP multicast carries the live incremental stream. TCP carries snapshots and replay. "
        "Neither can do the other's job.",
    )

    # UDP lane
    ax.text(3, 86.0, "LIVE PATH  —  UDP multicast", fontsize=BOX_TITLE, fontweight="bold")
    box(ax, 3.0, 62.0, 19.0, 18.0, "Venue A / B lines",
        "same sequences on\ntwo multicast groups\nfirst copy wins", BLUE)
    box(ax, 25.0, 62.0, 20.0, 18.0, "Kernel socket",
        "IP_ADD_MEMBERSHIP\nSO_RCVBUF sized for\nbursts, SO_RXQ_OVFL\ncounts what was lost", BLUE)
    box(ax, 48.0, 62.0, 20.0, 18.0, "UdpMulticastReceiver",
        "recvmmsg batch of 32\nSO_TIMESTAMPNS\nMSG_TRUNC dropped\nand counted", BLUE)
    box(ax, 71.0, 62.0, 26.0, 18.0, "FeedHandler::on_datagram",
        "one datagram is one packet\ndecode, prescan, sequence,\napply, publish", TEAL)
    for a, b in ((22.0, 25.0), (45.0, 48.0), (68.0, 71.0)):
        arrow(ax, (a + 0.4, 71.0), (b - 0.4, 71.0))
    note(
        ax,
        3.0,
        58.5,
        "No delivery guarantee, no ordering guarantee, no retransmission, duplicates are normal.\n"
        "Datagram boundaries ARE preserved: a partial datagram is never delivered, so framing is free.",
    )

    # TCP lane
    ax.text(3, 46.0, "RECOVERY PATH  —  TCP", fontsize=BOX_TITLE, fontweight="bold")
    box(ax, 3.0, 22.0, 19.0, 18.0, "Recovery service",
        "snapshot as of\nsequence N, then\nreplay of N+1...", AMBER)
    box(ax, 25.0, 22.0, 20.0, 18.0, "TcpRecoveryClient",
        "connect, TCP_NODELAY\nsend_all loop\nread -> bytes / 0 / -1", AMBER)
    box(ax, 48.0, 22.0, 20.0, 18.0, "StreamFramer",
        "byte stream, NOT\nmessages: partial reads,\ncoalesced messages,\nbounded buffer", TEAL)
    box(ax, 71.0, 22.0, 26.0, 18.0, "FeedHandler::perform_recovery",
        "clear book, apply snapshot,\nstitch at SnapshotComplete,\nthen replay", GREEN)
    for a, b in ((22.0, 25.0), (45.0, 48.0), (68.0, 71.0)):
        arrow(ax, (a + 0.4, 31.0), (b - 0.4, 31.0))
    note(
        ax,
        3.0,
        18.5,
        "Reliable and ordered, so nothing is lost — but head-of-line blocking means one slow byte\n"
        "delays everything behind it. That is acceptable for recovery and unacceptable for the live feed.",
    )

    arrow(ax, (79.0, 61.4), (79.0, 40.6), "gap detected:\nrequest snapshot", dashed=True,
          label_offset=(-8.5, 0.0))
    arrow(ax, (90.0, 40.6), (90.0, 61.4), "stitched:\nresume live", dashed=True,
          label_offset=(6.5, 0.0))

    note(
        ax,
        3.0,
        12.0,
        "NOT IMPLEMENTED, discussed as evolutions: NIC hardware timestamps, busy polling, RSS with\n"
        "multiple queues, CPU isolation and affinity pinning, AF_XDP, DPDK and other kernel bypass.\n"
        "The Linux adapters here use ordinary sockets so the reference implementation stays portable\n"
        "and the demo and tests never need a network.",
    )
    return save(fig, outdir, "02_udp_live_tcp_recovery.png")


# ---------------------------------------------------------------------------
# 3. Packet-to-book lifecycle
# ---------------------------------------------------------------------------
def diagram_lifecycle(outdir: str) -> str:
    fig, ax = new_axes(
        11.6,
        11.4,
        "3. Lifecycle of one datagram",
        "Every step can reject. Rejection is an explicit status, never an exception and never a guess.",
    )

    steps = [
        ("1  Receive", "recvmmsg fills a fixed buffer;\nno allocation per datagram", BLUE),
        ("2  Packet header", "magic, version, channel, session,\nsequence, message count, length", TEAL),
        ("3  Prescan payload", "walk message headers only:\nlengths tile the payload exactly\nand the count matches", TEAL),
        ("4  Sequence check", "in-order -> apply\nduplicate -> drop\ngap -> halt", AMBER),
        ("5  Decode messages", "explicit big-endian loads,\ninteger price ticks,\nno reinterpret_cast", TEAL),
        ("6  Map instrument", "venue id -> dense index;\nunknown id is rejected,\nnever auto-created", GREEN),
        ("7  Mutate L3 book", "add / execute / cancel /\ndelete / replace, then\ninvariants still hold", GREEN),
        ("8  Publish", "TopOfBook on change, depth,\nBookUpdate per event —\nall by value", LILAC),
    ]

    y = 80.0
    h = 8.9
    for title, body, fill in steps:
        box(ax, 6.0, y, 52.0, h, title, body, fill, title_size=9.6, body_size=7.6)
        if y > 12.0:
            arrow(ax, (32.0, y - 0.6), (32.0, y - 2.2))
        y -= h + 1.6

    rejects = [
        "truncated / oversized datagram\ncounted and dropped",
        "bad magic or version,\ndeclared length mismatch",
        "message boundaries or count\nwrong -> reject whole packet",
        "gap -> book untrusted,\nlater packets suppressed",
        "unknown type is skipped\nby its declared length",
        "UnknownInstrument",
        "DuplicateOrderId,\nUnknownOrderId,\nPoolExhausted",
    ]
    ax.text(63.0, 89.0, "REJECTION PATHS", fontsize=8.4, color="#a8555a", fontweight="bold",
            va="top")
    ry = 80.0 + h / 2.0
    for text in rejects:
        arrow(ax, (58.6, ry), (62.4, ry), color="#a8555a", label="")
        ax.text(63.4, ry, text, fontsize=7.4, color="#a8555a", va="center", linespacing=1.45)
        ry -= h + 1.6

    note(
        ax,
        63.4,
        14.0,
        "ATOMICITY\nSteps 2-4 all complete before\nstep 7 touches any state, so a\n"
        "rejected packet cannot leave the\nbook half-updated. That is the\n"
        "whole reason the prescan in\nstep 3 exists.",
        size=7.6,
    )
    return save(fig, outdir, "03_packet_to_book_lifecycle.png")


# ---------------------------------------------------------------------------
# 4. Gap and recovery state machine
# ---------------------------------------------------------------------------
def diagram_state_machine(outdir: str) -> str:
    fig, ax = new_axes(
        13.6,
        8.8,
        "4. Feed state machine: gap detection and recovery",
        "The rule: an incremental L3 book must never silently continue past an unreconciled "
        "sequence gap.",
    )

    states = {
        "Initialising": (5.0, 62.0, 19.0, 13.0, GREY,
                         "no packet seen yet\nbook not trusted"),
        "Synchronised": (32.0, 62.0, 21.0, 13.0, GREEN,
                         "increments applied\nbook trusted"),
        "GapDetected": (61.0, 62.0, 20.0, 13.0, RED,
                        "increments suppressed\nbook stale, not wrong"),
        "Recovering": (61.0, 38.0, 20.0, 13.0, AMBER,
                       "snapshot + replay\nstill not trusted"),
        "Failed": (61.0, 14.0, 20.0, 13.0, RED,
                   "attempts exhausted\noperator intervention"),
    }
    for name, (x, y, w, h, fill, body) in states.items():
        box(ax, x, y, w, h, name, body, fill, title_size=10.0, body_size=7.8)

    arrow(ax, (24.6, 68.5), (31.4, 68.5), "first packet", label_offset=(0, 3.6))
    arrow(ax, (53.6, 68.5), (60.4, 68.5), "sequence gap", label_offset=(0, 3.6))
    arrow(ax, (68.0, 61.4), (68.0, 51.6), "begin_recovery\nwhile attempts\nremain", label_offset=(-9.5, 0))
    arrow(ax, (61.0, 44.5), (44.0, 62.0), "snapshot applied,\nstitched at N,\nreplay done",
          rad=0.25, label_offset=(-6.0, -6.0))
    arrow(ax, (79.0, 51.6), (79.0, 61.4), "timeout or source\nunavailable:\nretry allowed",
          label_offset=(10.5, 0))
    arrow(ax, (71.0, 37.4), (71.0, 27.6), "attempts\nexhausted", label_offset=(-7.5, 0))

    # Self-transition: drawn well clear of the state box so the arc never clips it.
    ax.add_patch(patches.FancyArrowPatch((37.0, 75.4), (48.0, 75.4),
                 connectionstyle="arc3,rad=-0.9",
                 arrowstyle="-|>,head_width=0.28,head_length=0.6",
                 color=EDGE, linewidth=1.25))
    ax.text(42.5, 84.0, "in-order packets applied,\nduplicates dropped",
            fontsize=NOTE_SIZE, color=MUTED, ha="center", va="bottom", linespacing=1.4)

    note(
        ax,
        5.0,
        32.0,
        "WHY HALTING IS THE ONLY SAFE CHOICE\n"
        "The missing packets may have carried the add for an order a later execute references, or\n"
        "the delete for an order still resting locally. Applying increments across the hole produces\n"
        "state that is wrong in an unbounded way — and plausible-looking, which is worse. A visibly\n"
        "stale book is recoverable; a quietly wrong book is not.\n\n"
        "WHAT THE STITCH IS\n"
        "The snapshot declares itself complete as of sequence N (SnapshotComplete.last_sequence).\n"
        "The tracker is resynchronised to N+1, so replayed packets up to N are duplicates and the\n"
        "live stream resumes exactly where the snapshot ended. The overlap is deliberate: duplicate\n"
        "detection is what makes it harmless.",
    )
    return save(fig, outdir, "04_gap_recovery_state_machine.png")


# ---------------------------------------------------------------------------
# 5. L3 data model
# ---------------------------------------------------------------------------
def diagram_l3_model(outdir: str) -> str:
    fig, ax = new_axes(
        14.0,
        8.8,
        "5. L3 order-book data model",
        "Individual resting orders plus aggregated level state. Level 3 is what makes queue "
        "position knowable.",
    )

    box(ax, 3.0, 73.0, 27.0, 13.5, "OrderIndex", "unordered_map<OrderId, NodeIndex>\n"
        "execute / cancel / delete / replace\ncarry no price or side:\nthe order id is the key", GREY,
        title_size=9.6, body_size=7.5)
    box(ax, 3.0, 55.0, 27.0, 14.0, "NodePool<OrderNode>", "one allocation at construction\n"
        "4-byte index handles\nLIFO free list, bounded:\nexhaustion is a status", GREY,
        title_size=9.6, body_size=7.5)

    box(ax, 35.0, 76.0, 29.0, 10.5, "bids: map<Price, PriceLevel, greater>",
        "descending, so begin() is the best bid", AMBER, title_size=9.0, body_size=7.6)
    box(ax, 67.0, 76.0, 29.0, 10.5, "asks: map<Price, PriceLevel, less>",
        "ascending, so begin() is the best ask", AMBER, title_size=9.0, body_size=7.6)

    # FIFO chain at one level.
    box(ax, 35.0, 57.0, 61.0, 11.0, "PriceLevel @ 10000",
        "total_quantity = 250     order_count = 3     head -> ... -> tail", GREEN,
        title_size=9.6, body_size=7.8)
    node_x = [35.0, 57.0, 79.0]
    labels = [
        "OrderNode\nid=1001  qty=100\noldest: front of queue",
        "OrderNode\nid=1002  qty=50",
        "OrderNode\nid=1005  qty=100\nnewest: tail",
    ]
    for x, text in zip(node_x, labels):
        box(ax, x, 38.5, 17.0, 11.5, "", text, TEAL, body_size=7.4, title_size=7.4)
    for i in range(2):
        arrow(ax, (node_x[i] + 17.7, 45.8), (node_x[i + 1] - 0.7, 45.8), "next",
              label_offset=(0, 1.5), label_size=7.2)
        arrow(ax, (node_x[i + 1] - 0.7, 42.2), (node_x[i] + 17.7, 42.2), "prev", color=MUTED,
              label_offset=(0, -2.1), label_size=7.2)
    arrow(ax, (44.0, 56.6), (44.0, 51.0), "head", label_offset=(-3.4, 0.0))
    arrow(ax, (88.0, 56.6), (88.0, 51.0), "tail", label_offset=(3.0, 0.0))
    arrow(ax, (30.4, 81.0), (34.4, 81.0))
    arrow(ax, (16.5, 69.4), (16.5, 72.6))
    arrow(ax, (30.4, 62.5), (34.4, 62.5))
    note(ax, 3.0, 53.0,
         "Nodes are pool slots reached by index, not heap objects:\n"
         "levels and the index both refer to the same NodeIndex.", size=7.4)

    box(ax, 3.0, 19.0, 45.0, 13.0, "Derived views (published by value)",
        "TopOfBook: best price, aggregate quantity, order count per side\n"
        "DepthSnapshot: up to kMaxDepthLevels aggregated levels per side\n"
        "BookUpdate: one event per applied message", LILAC, title_size=9.4, body_size=7.6)
    arrow(ax, (40.0, 38.1), (30.0, 33.4), "aggregated,\nthen copied out",
          label_offset=(-8.0, 0.5), label_size=7.2)

    note(
        ax,
        52.0,
        34.0,
        "INVARIANTS ENFORCED AND TESTED\n"
        "I1  index size == nodes reachable from levels\n"
        "I2  every member is in the index at the right\n"
        "      node, price and side\n"
        "I3  level aggregate == sum/count of members\n"
        "I4  no empty level left in the map\n"
        "I6  no live order with zero quantity\n"
        "I7  head/tail/prev/next are consistent\n"
        "+   pool occupancy == live order count\n"
        "+   crossed book is flagged as data quality,\n"
        "      not treated as structural corruption",
        size=7.8,
    )
    note(
        ax,
        3.0,
        16.0,
        "DOCUMENTED EVOLUTIONS, NOT IMPLEMENTED: sparse price ladder (array indexed by tick),\n"
        "bitmap best-price search, Robin Hood open-addressing order index, per-instrument sharding,\n"
        "cache-line-aware node layout. std::map is the honest starting point: O(log n) with pointer\n"
        "chasing, correct and readable, and the profile decides what replaces it.",
    )
    return save(fig, outdir, "05_l3_data_model.png")


# ---------------------------------------------------------------------------
# 6. Threading and ownership
# ---------------------------------------------------------------------------
def diagram_threading(outdir: str) -> str:
    fig, ax = new_axes(
        13.4,
        8.6,
        "6. Threading and ownership model",
        "Single writer by design. Nothing that crosses an ownership boundary is a reference into "
        "mutable book internals.",
    )

    ax.text(
        62.0,
        88.5,
        "what crosses the boundary:  TopOfBook / DepthSnapshot / BookUpdate,  BY VALUE",
        ha="center",
        va="top",
        fontsize=8.2,
        color=EDGE,
        fontweight="bold",
    )

    ax.add_patch(
        patches.FancyBboxPatch(
            (3.0, 38.0),
            56.0,
            42.0,
            boxstyle="round,pad=0.8,rounding_size=2.0",
            linewidth=1.3,
            edgecolor=EDGE,
            facecolor="#f4f8fb",
        )
    )
    ax.text(31.0, 77.0, "FEED THREAD  (single writer, hot path)", ha="center",
            fontsize=BOX_TITLE, fontweight="bold")

    box(ax, 6.0, 62.0, 23.0, 11.0, "DatagramSource", "owned by the caller,\nborrowed by run()", BLUE,
        title_size=9.2, body_size=7.5)
    box(ax, 33.0, 62.0, 23.0, 11.0, "Decoder + prescan", "no state, no allocation", TEAL,
        title_size=9.2, body_size=7.5)
    box(ax, 6.0, 48.0, 23.0, 11.5, "SequenceTracker\nRecoveryController", "owned by FeedHandler",
        AMBER, title_size=9.2, body_size=7.5)
    box(ax, 33.0, 48.0, 23.0, 11.5, "InstrumentMap +\nOrderBook per instrument",
        "owned by FeedHandler via unique_ptr", GREEN, title_size=9.0, body_size=7.4)
    box(ax, 6.0, 39.5, 50.0, 7.0, "FeedMetrics",
        "plain counters: no atomics needed on a single writer", GREY,
        title_size=9.2, body_size=7.5)

    ax.add_patch(
        patches.FancyBboxPatch(
            (64.0, 38.0),
            33.0,
            42.0,
            boxstyle="round,pad=0.8,rounding_size=2.0",
            linewidth=1.3,
            edgecolor=EDGE,
            facecolor="#faf7fd",
        )
    )
    ax.text(80.5, 77.0, "CONSUMER SIDE", ha="center", fontsize=BOX_TITLE, fontweight="bold")
    box(ax, 66.5, 58.0, 28.0, 15.0, "Default: direct dispatch",
        "publisher called inline on the\nfeed thread; no queue, no copy\nbeyond the value type,\n"
        "lowest latency", LILAC, title_size=9.2, body_size=7.5)
    box(ax, 66.5, 40.0, 28.0, 15.5, "Optional: bounded SpscRing",
        "one producer, one consumer\nfull -> drop and count,\nnever block the feed thread,\n"
        "never grow", LILAC, title_size=9.2, body_size=7.5)

    arrow(ax, (59.6, 67.5), (66.1, 65.5))
    arrow(ax, (59.6, 53.0), (66.1, 48.5), dashed=True)

    note(
        ax,
        3.0,
        34.0,
        "THE OWNERSHIP RULE\n"
        "Never expose a reference into mutable book internals across an ownership boundary. A published\n"
        "const OrderNode& would dangle the moment that order is executed and its pool slot is reused, and\n"
        "a const OrderBook& would let a consumer read a half-applied packet. Published types are small,\n"
        "fixed-size, copyable values — which is also why a queue can carry them without allocating.\n\n"
        "EVENT ROUTER vs DISRUPTOR — NOT SYNONYMS\n"
        "An event router is a RESPONSIBILITY: deciding which consumer receives which instrument or event\n"
        "kind. A Disruptor is an IMPLEMENTATION: a preallocated ring with published sequence numbers and\n"
        "multiple independent cursors. This project needs the first and, at most, a single-purpose SPSC\n"
        "ring for the second. Building a generic MPMC framework before a measurement demands it adds\n"
        "cache-line contention, ordering subtleties and debugging cost for no proven gain.",
        size=7.9,
    )
    return save(fig, outdir, "06_threading_ownership.png")


# ---------------------------------------------------------------------------
# 7. Reference implementation vs production evolution
# ---------------------------------------------------------------------------
def diagram_reference_vs_production(outdir: str) -> str:
    fig, ax = new_axes(
        14.2,
        9.0,
        "7. Reference implementation vs production evolution",
        "Three tiers, kept honest: what runs deterministically, what is a portable adapter, and what "
        "is argued for but not built.",
    )

    col_w = 29.5
    xs = [3.0, 35.0, 67.0]
    heads = [
        ("TIER 1  deterministic reference", GREEN,
         "compiles, runs, and is fully tested\nwith no network and no threads"),
        ("TIER 2  Linux adapters", BLUE,
         "real sockets, ordinary syscalls;\nnot required by demo or tests"),
        ("TIER 3  documented evolutions", GREY,
         "explained and justified,\ndeliberately NOT implemented"),
    ]
    for (title, fill, body), x in zip(heads, xs):
        box(ax, x, 76.0, col_w, 12.0, title, body, fill, title_size=9.6, body_size=7.6)

    tier1 = [
        "Original ITCH-inspired wire format",
        "Bounds-checked big-endian decode",
        "Payload prescan + packet validation",
        "PacketBuilder with corruption hooks",
        "FakeDatagramSource / FakeByteStreamSource",
        "StreamFramer (bounded, compacting)",
        "SequenceTracker: order, dupes, gaps",
        "RecoveryController state machine",
        "FakeRecoverySource snapshot + replay",
        "InstrumentMap with dense indices",
        "L3 OrderBook, FIFO within level",
        "Fixed-capacity NodePool",
        "Invariant checker as a test oracle",
        "Publishers: null, fanout, recording",
        "Bounded SPSC ring (optional path)",
        "ManualClock for deterministic time",
        "FeedMetrics + accounting identity",
        "11 test suites, demo replay app",
    ]
    tier2 = [
        "UdpMulticastReceiver",
        "  socket / bind / IP_ADD_MEMBERSHIP",
        "  SO_REUSEADDR, SO_RCVBUF",
        "  recvmmsg batching (32)",
        "  SO_TIMESTAMPNS via cmsg",
        "  SO_RXQ_OVFL overflow accounting",
        "  MSG_TRUNC handling, non-blocking",
        "TcpRecoveryClient",
        "  connect, TCP_NODELAY",
        "  send_all loop for partial writes",
        "  read mapped to the source contract",
        "",
        "  Both are guarded by __linux__ and sit",
        "  behind the same interfaces as the fakes,",
        "  so correctness tests never touch a",
        "  socket and CI never binds a multicast",
        "  group.",
    ]
    tier3 = [
        "Kernel bypass: AF_XDP, DPDK",
        "NIC hardware timestamping, PTP",
        "Busy polling, SO_BUSY_POLL",
        "RSS, multiple queues, CPU isolation",
        "Huge pages, NUMA-local buffers",
        "Sparse price ladder by tick index",
        "Bitmap best-price search",
        "Robin Hood open-addressing index",
        "Per-instrument shard per core",
        "Cache-line-aware node layout",
        "Prefetch and branch-free updates",
        "A/B line arbitration in hardware",
        "Multi-venue normalisation layer",
        "Persistent capture and replay tooling",
        "Generic Disruptor-style framework",
        "  (only if a measurement demands it)",
    ]

    for x, items, fill in ((xs[0], tier1, GREEN), (xs[1], tier2, BLUE), (xs[2], tier3, GREY)):
        ax.add_patch(
            patches.FancyBboxPatch(
                (x, 12.0),
                col_w,
                60.0,
                boxstyle="round,pad=0.6,rounding_size=1.6",
                linewidth=1.0,
                edgecolor=EDGE,
                facecolor=fill,
                alpha=0.55,
            )
        )
        y = 68.0
        for item in items:
            marker = "" if item.startswith("  ") or item == "" else "· "
            ax.text(x + 1.6, y, f"{marker}{item.strip()}" if marker else item,
                    fontsize=7.5, color=INK if marker else MUTED, va="top")
            y -= 3.15

    note(
        ax,
        3.0,
        10.5,
        "WHY THE TIERS ARE SEPARATE: a reference implementation that needs a network cannot be trusted "
        "as a correctness baseline,\nand an optimisation that is not measured cannot be defended. "
        "Tier 1 is the specification of behaviour; tier 2 shows the\nsyscalls are understood; "
        "tier 3 is the roadmap, with the argument for each step and the measurement that would "
        "justify it.",
    )
    return save(fig, outdir, "07_reference_vs_production.png")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    default_out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "png")
    parser.add_argument("--outdir", default=default_out)
    args = parser.parse_args()
    os.makedirs(args.outdir, exist_ok=True)

    generators = (
        diagram_end_to_end,
        diagram_udp_tcp,
        diagram_lifecycle,
        diagram_state_machine,
        diagram_l3_model,
        diagram_threading,
        diagram_reference_vs_production,
    )
    for gen in generators:
        print("wrote", gen(args.outdir))


if __name__ == "__main__":
    main()
