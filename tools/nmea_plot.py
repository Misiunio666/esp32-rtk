#!/usr/bin/env python3
"""Plot a track recorded by the ESP32 RTK logger with its accuracy and fix statistics.

The map draws the track as a corridor whose width is the horizontal position error
(true scale in metres: half-width = K x sigma_h, K set by --width-scale), coloured by fix
type, with a thin centreline on top. --basemap puts aerial imagery under the overview map;
it needs network access and sends the track's bounding box to the imagery server. Below the map an elevation profile shows height over
time (or sample number when the file has no date) with a +-sigma_v band. Side panels show
horizontal / vertical error and satellites over time, plus a small overview map of the plain track. A per-fix-type summary is printed to stdout.

Errors come from $PQTMEPE (LC29H(DA)) or GST, as parsed by nmea2gpx.py.

Examples:
    nmea_plot.py 20261030_132702.nmea              # -> 20261030_132702_stats.png
    nmea_plot.py --width-scale 10 track.nmea       # exaggerate the corridor 10x
    nmea_plot.py --show track.nmea                 # interactive window (zoom keeps scale)
    nmea_plot.py -o track.svg track.nmea           # vector: zoom in to see the cm-wide RTK fixed corridor
    nmea_plot.py --svg *.nmea                      # -> <name>_stats.svg for each file
    nmea_plot.py --fixed-x10 track.nmea            # RTK fixed corridor and line 10x wider (--fixed-scale K for other factors)
    nmea_plot.py --fixed-x100 track.nmea           # ... 100x wider
    nmea_plot.py --basemap geoportal track.nmea    # aerial imagery on the overview (Poland)
    nmea_plot.py --basemap esri track.nmea         # ... worldwide
"""

import argparse
import io
import math
import statistics
import sys
import urllib.parse
import urllib.request
from pathlib import Path

import matplotlib

from nmea2gpx import MIN_QUALITY, QUALITY_RANK, read_points

EARTH_RADIUS = 6371000.0
# A time gap longer than this breaks the track line
MAX_GAP_S = 5.0

# Fix classes, best first. Colours are the first three slots of the dataviz reference palette
# (aqua, orange, blue), which stay distinguishable for colour-blind readers; each class is also
# named in the legend so colour never carries the meaning alone.
FIX_CLASSES = [
    ("RTK fixed", (4,), "#1baf7a", "#bfe8d8"),
    ("RTK float", (5,), "#eb6834", "#f9d2c2"),
    ("GPS / DGPS", (1, 2, 3, 6), "#2a78d6", "#c6dcf5"),
]
# Centreline width [pt] per fix class. RTK fixed gets a hairline so its cm-wide corridor isn't
# hidden under the line when zoomed in.
CENTRELINE_PT = [0.3, 1.0, 1.0]
# Cap for the scaled RTK fixed centreline in raster output, so at --fixed-x100 the line doesn't
# cover its own (then visible) corridor
FIXED_CENTRELINE_MAX_PT = 3.0
# In vector output the RTK fixed centreline is sized in ground metres instead, so it stays inside
# its corridor at any zoom: 1 mm is below the narrowest fixed corridor seen (2 x 2.2 mm).
FIXED_CENTRELINE_VECTOR_M = 0.001
VECTOR_FORMATS = {".svg", ".svgz", ".pdf", ".eps", ".ps"}
# Overview map line width [pt], same for every fix class
OVERVIEW_PT = 1.5
INK, INK_MUTED, GRID = "#0b0b0b", "#898781", "#e1e0d9"
# White casing around the overview track where it lies over imagery
BASEMAP_CASING_PT = 3.6
BASEMAP_MAX_PX = 1600
# Both servers render any lon/lat box in EPSG:4326, which maps linearly onto the local east/north metres
BASEMAPS = {
    "geoportal": ("https://mapy.geoportal.gov.pl/wss/service/PZGIK/ORTO/WMS/StandardResolution",
                  "Orthophoto: GUGiK, geoportal.gov.pl"),
    "esri": ("https://services.arcgisonline.com/ArcGIS/rest/services/World_Imagery/MapServer/export",
             "Imagery: Esri, Maxar, Earthstar Geographics, and the GIS User Community"),
}


def fix_class(quality):
    for i, (_, qualities, _, _) in enumerate(FIX_CLASSES):
        if quality in qualities:
            return i
    return len(FIX_CLASSES) - 1


def sigma_h(p):
    if p["sd_lat"] is None or p["sd_lon"] is None:
        return None
    return math.hypot(p["sd_lat"], p["sd_lon"])


def local_xy(points):
    """East/north metres relative to the track's mean position (equirectangular, fine for km-sized tracks)."""
    lat0 = statistics.fmean(p["lat"] for p in points)
    lon0 = statistics.fmean(p["lon"] for p in points)
    k = math.cos(math.radians(lat0))
    for p in points:
        p["x"] = math.radians(p["lon"] - lon0) * k * EARTH_RADIUS
        p["y"] = math.radians(p["lat"] - lat0) * EARTH_RADIUS
    return lat0, lon0


def connected(a, b):
    if a["time"] and b["time"]:
        return (b["time"] - a["time"]).total_seconds() <= MAX_GAP_S
    return True


def percentile(values, q):
    v = sorted(values)
    if not v:
        return None
    i = (len(v) - 1) * q
    lo = int(i)
    hi = min(lo + 1, len(v) - 1)
    return v[lo] + (v[hi] - v[lo]) * (i - lo)


def fmt_m(v):
    if v is None:
        return "-"
    return f"{v * 100:.1f} cm" if v < 1 else f"{v:.2f} m"


def summarize(points):
    """Returns (header lines, table rows) describing the track."""
    t0 = next((p["time"] for p in points if p["time"]), None)
    t1 = next((p["time"] for p in reversed(points) if p["time"]), None)
    duration = (t1 - t0).total_seconds() if t0 and t1 else None
    dist = sum(math.hypot(b["x"] - a["x"], b["y"] - a["y"])
               for a, b in zip(points, points[1:]) if connected(a, b))
    gaps = [(b["time"] - a["time"]).total_seconds() for a, b in zip(points, points[1:])
            if a["time"] and b["time"]]
    first_fixed = next((p["time"] for p in points if p["quality"] == 4), None)

    head = [f"{len(points)} epochs"]
    if duration is not None:
        head.append(f"{t0:%Y-%m-%d %H:%M:%S}-{t1:%H:%M:%S} UTC ({duration / 60:.1f} min)")
    head.append(f"distance {dist:.1f} m")
    if gaps:
        head.append(f"longest gap {max(gaps):.0f} s")
    if first_fixed and t0:
        head.append(f"first RTK fixed after {(first_fixed - t0).total_seconds():.0f} s")

    rows = []
    for i, (name, _, _, _) in enumerate(FIX_CLASSES):
        sel = [p for p in points if fix_class(p["quality"]) == i]
        if not sel:
            continue
        h = [v for v in map(sigma_h, sel) if v is not None]
        v = [p["sd_alt"] for p in sel if p["sd_alt"] is not None]
        rows.append([name, str(len(sel)), f"{100 * len(sel) / len(points):.0f}%",
                     fmt_m(statistics.median(h)) if h else "-", fmt_m(percentile(h, 0.95)),
                     fmt_m(statistics.median(v)) if v else "-", fmt_m(percentile(v, 0.95))])
    return head, rows


TABLE_HEADER = ["fix", "epochs", "share", "σh median", "σh 95%", "σv median", "σv 95%"]


def print_summary(path, head, rows):
    print(f"{path}: " + ", ".join(head))
    widths = [max(len(r[c]) for r in rows + [TABLE_HEADER]) for c in range(len(TABLE_HEADER))]
    for r in [TABLE_HEADER] + rows:
        print("  " + "  ".join(s.rjust(w) if c else s.ljust(w) for c, (s, w) in enumerate(zip(r, widths))))


def corridor(points, width_scale, fixed_scale=1.0):
    """Per fix class: segment quads and joint circles whose half-width is width_scale * sigma_h,
    times fixed_scale for RTK fixed."""
    quads = [[] for _ in FIX_CLASSES]
    joints = [[] for _ in FIX_CLASSES]
    scale = [width_scale * (fixed_scale if i == 0 else 1) for i in range(len(FIX_CLASSES))]
    for a, b in zip(points, points[1:]):
        ra, rb = sigma_h(a), sigma_h(b)
        if ra is None or rb is None or not connected(a, b):
            continue
        dx, dy = b["x"] - a["x"], b["y"] - a["y"]
        length = math.hypot(dx, dy)
        if length == 0:
            continue
        nx, ny = -dy / length, dx / length
        # Each end keeps its own class's scale: a float->fixed segment must not get a 10x float width
        ra, rb = ra * scale[fix_class(a["quality"])], rb * scale[fix_class(b["quality"])]
        quads[fix_class(b["quality"])].append([
            (a["x"] + nx * ra, a["y"] + ny * ra), (b["x"] + nx * rb, b["y"] + ny * rb),
            (b["x"] - nx * rb, b["y"] - ny * rb), (a["x"] - nx * ra, a["y"] - ny * ra)])
    for p in points:
        r = sigma_h(p)
        if r is not None:
            c = fix_class(p["quality"])
            joints[c].append((p["x"], p["y"], 2 * r * scale[c]))
    return quads, joints


def fetch_imagery(source, lat0, lon0, xlim, ylim):
    """Aerial image covering the given east/north metre limits around lat0, lon0."""
    from matplotlib import pyplot as plt

    k = math.cos(math.radians(lat0))
    west, east = (lon0 + math.degrees(x / (EARTH_RADIUS * k)) for x in xlim)
    south, north = (lat0 + math.degrees(y / EARTH_RADIUS) for y in ylim)
    dx, dy = xlim[1] - xlim[0], ylim[1] - ylim[0]
    scale = BASEMAP_MAX_PX / max(dx, dy)
    width, height = max(1, round(dx * scale)), max(1, round(dy * scale))
    bbox = f"{west:.8f},{south:.8f},{east:.8f},{north:.8f}"
    if source == "geoportal":
        query = {"SERVICE": "WMS", "VERSION": "1.1.1", "REQUEST": "GetMap", "LAYERS": "Raster", "STYLES": "",
                 "SRS": "EPSG:4326", "BBOX": bbox, "WIDTH": width, "HEIGHT": height, "FORMAT": "image/jpeg"}
    else:
        query = {"bbox": bbox, "bboxSR": 4326, "imageSR": 4326, "size": f"{width},{height}",
                 "format": "jpg", "f": "image"}
    request = urllib.request.Request(BASEMAPS[source][0] + "?" + urllib.parse.urlencode(query),
                                     headers={"User-Agent": "esp32-rtk nmea_plot"})
    with urllib.request.urlopen(request, timeout=60) as response:
        kind, data = response.headers.get_content_type(), response.read()
    if not kind.startswith("image/"):
        raise OSError(f"server returned {kind}: {data[:200]!r}")
    return plt.imread(io.BytesIO(data), format="jpeg")


def add_basemap(ax, source, lat0, lon0):
    """Draws imagery under whatever the axes currently show. The figure must be laid out first."""
    xlim, ylim = ax.get_xlim(), ax.get_ylim()
    try:
        image = fetch_imagery(source, lat0, lon0, xlim, ylim)
    except (OSError, ValueError) as e:
        print(f"basemap not available, plotting without it: {e}", file=sys.stderr)
        return False
    ax.imshow(image, extent=(*xlim, *ylim), aspect=ax.get_aspect(), interpolation="antialiased", zorder=0)
    ax.set_xlim(xlim)
    ax.set_ylim(ylim)
    ax.grid(False)
    return True


def style_axes(ax):
    ax.grid(True, color=GRID, linewidth=0.6)
    ax.set_axisbelow(True)
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)
    for side in ("left", "bottom"):
        ax.spines[side].set_color("#c3c2b7")
    ax.tick_params(colors=INK_MUTED, labelsize=8)


def time_series(ax, points, values, ylabel, log=False):
    """Scatter of values over time, coloured by fix class, joined by a muted line."""
    xs = [p["time"] for p in points]
    ax.plot(xs, values, color=GRID, linewidth=1, zorder=1)
    for i, (_, _, color, _) in enumerate(FIX_CLASSES):
        sel = [(x, v) for x, v, p in zip(xs, values, points)
               if v is not None and fix_class(p["quality"]) == i]
        if sel:
            ax.scatter(*zip(*sel), s=6, color=color, linewidths=0, zorder=2)
    if log:
        ax.set_yscale("log")
    ax.set_ylabel(ylabel, color=INK_MUTED, fontsize=8)
    style_axes(ax)


def elevation_profile(ax, points, ellipsoidal):
    """Height over time (or sample number) with a +-sigma_v band tinted by fix class."""
    key = "alt_ellipsoid" if ellipsoidal else "alt_msl"
    use_time = all(p["time"] for p in points)
    xs = [p["time"] for p in points] if use_time else list(range(len(points)))
    zs = [p[key] for p in points]

    for i, (_, _, _, tint) in enumerate(FIX_CLASSES):
        lo = [z - p["sd_alt"] if z is not None and p["sd_alt"] is not None else math.nan
              for z, p in zip(zs, points)]
        hi = [z + p["sd_alt"] if z is not None and p["sd_alt"] is not None else math.nan
              for z, p in zip(zs, points)]
        mask = [fix_class(p["quality"]) == i for p in points]
        if any(mask):
            ax.fill_between(xs, lo, hi, where=mask, color=tint, linewidth=0, zorder=0)

    # Muted line, broken at time gaps, under points coloured by fix class
    line_z = list(zs)
    for k in range(1, len(points)):
        if not connected(points[k - 1], points[k]):
            line_z[k] = math.nan
    ax.plot(xs, [math.nan if z is None else z for z in line_z], color=INK_MUTED, linewidth=0.8, zorder=1)
    for i, (_, _, color, _) in enumerate(FIX_CLASSES):
        sel = [(x, z) for x, z, p in zip(xs, zs, points) if z is not None and fix_class(p["quality"]) == i]
        if sel:
            ax.scatter(*zip(*sel), s=6, color=color, linewidths=0, zorder=2)

    # Scale to the heights, not the band: a GPS-only sigma_v of 20+ m would flatten the profile
    valid = [z for z in zs if z is not None]
    if valid:
        z0, z1 = min(valid), max(valid)
        pad = max((z1 - z0) * 0.1, 0.5)
        ax.set_ylim(z0 - pad, z1 + pad)
    ax.set_ylabel("ellipsoidal height [m]" if ellipsoidal else "height above geoid [m]",
                  color=INK_MUTED, fontsize=8)
    ax.set_xlabel("time (UTC)" if use_time else "sample", color=INK_MUTED, fontsize=8)
    ax.set_title("Elevation profile — band ±σv", loc="left", fontsize=10, color=INK)
    style_axes(ax)
    return use_time


def plot(path, points, out, width_scale, show, ellipsoidal, fixed_scale=1.0, basemap=None):
    from matplotlib import dates as mdates
    from matplotlib import pyplot as plt
    from matplotlib.collections import EllipseCollection, LineCollection, PolyCollection
    from matplotlib.lines import Line2D

    lat0, lon0 = local_xy(points)
    head, rows = summarize(points)
    print_summary(path, head, rows)

    fig = plt.figure(figsize=(15, 11), layout="constrained")
    fig.set_facecolor("#fcfcfb")
    grid = fig.add_gridspec(6, 2, width_ratios=[1.35, 1], height_ratios=[1, 1, 1, 1, 1.1, 0.9])
    ax_map = fig.add_subplot(grid[0:4, 0])
    ax_h = fig.add_subplot(grid[0, 1])
    ax_v = fig.add_subplot(grid[1, 1], sharex=ax_h)
    ax_sat = fig.add_subplot(grid[2, 1], sharex=ax_h)
    timed = all(p["time"] for p in points)
    ax_elev = fig.add_subplot(grid[4, 0], sharex=ax_h if timed else None)
    ax_tab = fig.add_subplot(grid[5, 0])
    ax_overview = fig.add_subplot(grid[3:6, 1])

    # Map: opaque light corridors first so overlaps don't darken, then start/end markers, then all
    # centrelines on top. Within each layer better fixes are drawn last: an RTK fixed stretch that
    # overlaps float or GPS track (e.g. standing still at the end) must not be painted over.
    def layer(base, i):
        return base + 0.01 * (len(FIX_CLASSES) - i)

    quads, joints = corridor(points, width_scale, fixed_scale)
    for i, (_, _, _, tint) in enumerate(FIX_CLASSES):
        if quads[i]:
            ax_map.add_collection(PolyCollection(quads[i], facecolors=tint, edgecolors="none",
                                                 zorder=layer(1, i)))
        if joints[i]:
            x, y, d = zip(*joints[i])
            ax_map.add_collection(EllipseCollection(d, d, 0, units="xy", offsets=list(zip(x, y)),
                                                    offset_transform=ax_map.transData,
                                                    facecolors=tint, edgecolors="none", zorder=layer(1, i)))
    segs = [[] for _ in FIX_CLASSES]
    for a, b in zip(points, points[1:]):
        if connected(a, b):
            segs[fix_class(b["quality"])].append([(a["x"], a["y"]), (b["x"], b["y"])])
    centrelines = [None] * len(FIX_CLASSES)
    for i, (_, _, color, _) in enumerate(FIX_CLASSES):
        if segs[i]:
            width = CENTRELINE_PT[i]
            if i == 0 and fixed_scale != 1:
                width = min(width * fixed_scale, FIXED_CENTRELINE_MAX_PT)
            centrelines[i] = LineCollection(segs[i], colors=color, linewidths=width, 
                                            capstyle="round", zorder=layer(2, i))
            ax_map.add_collection(centrelines[i])
    # Under the centrelines: the end marker sits on the last points, often an RTK fixed stretch
    ax_map.plot(points[0]["x"], points[0]["y"], "o", ms=7, mfc="white", mec=INK, zorder=1.5)
    ax_map.plot(points[-1]["x"], points[-1]["y"], "s", ms=7, mfc=INK, mec=INK, zorder=1.5)
    ax_map.autoscale_view()
    ax_map.set_aspect("equal", adjustable="datalim")
    ax_map.set_xlabel("east [m]", color=INK_MUTED, fontsize=8)
    ax_map.set_ylabel("north [m]", color=INK_MUTED, fontsize=8)
    style_axes(ax_map)
    width_note = "±σh" if width_scale == 1 else f"±{width_scale:g}×σh"
    if fixed_scale != 1:
        width_note += f", RTK fixed corridor and line ×{fixed_scale:g}"
    ax_map.set_title(f"Track — corridor width {width_note}, true scale\n"
                     f"origin {lat0:.6f}, {lon0:.6f}", loc="left", fontsize=10, color=INK)
    present = {fix_class(p["quality"]) for p in points}
    handles = [Line2D([], [], color=c, linewidth=6, solid_capstyle="butt", label=name)
               for i, (name, _, c, _) in enumerate(FIX_CLASSES) if i in present]
    handles += [Line2D([], [], marker="o", ls="", mfc="white", mec=INK, label="start"),
                Line2D([], [], marker="s", ls="", mfc=INK, mec=INK, label="end")]
    ax_map.legend(handles=handles, loc="best", fontsize=8, frameon=True, framealpha=0.9)

    time_series(ax_h, points, [sigma_h(p) for p in points], "σh [m]", log=True)
    time_series(ax_v, points, [p["sd_alt"] for p in points], "σv [m]", log=True)
    time_series(ax_sat, points, [p["sats"] for p in points], "satellites")
    ax_h.set_title("Accuracy and tracking over time (UTC)", loc="left", fontsize=10, color=INK)
    for ax in (ax_h, ax_v):
        ax.tick_params(labelbottom=False)
    ax_sat.xaxis.set_major_formatter(mdates.DateFormatter("%H:%M"))

    if elevation_profile(ax_elev, points, ellipsoidal):
        ax_elev.xaxis.set_major_formatter(mdates.DateFormatter("%H:%M"))

    # Overview: the bare track at a fixed line width, no error corridor
    for i, (_, _, color, _) in enumerate(FIX_CLASSES):
        if segs[i]:
            ax_overview.add_collection(LineCollection(segs[i], colors=color, linewidths=OVERVIEW_PT,
                                                      capstyle="round", joinstyle="round",
                                                      zorder=layer(2, i)))
    if basemap:
        ax_overview.add_collection(LineCollection([s for c in segs for s in c], colors="white",
                                                  linewidths=BASEMAP_CASING_PT, capstyle="round", zorder=1.9))
    ax_overview.autoscale_view()
    # With imagery, fill the whole panel rather than crop to a narrow strip around the track
    ax_overview.set_aspect("equal", adjustable="datalim" if basemap else "box")
    style_axes(ax_overview)
    ax_overview.set_title("Overview", loc="left", fontsize=9, color=INK)

    ax_tab.axis("off")
    ax_tab.set_title(" · ".join(head), loc="left", fontsize=9, color=INK)
    if rows:
        table = ax_tab.table(cellText=rows, colLabels=TABLE_HEADER, loc="upper left", cellLoc="right",
                             colLoc="right", edges="horizontal")
        table.auto_set_font_size(False)
        table.set_fontsize(8)
        for (r, c), cell in table.get_celld().items():
            cell.set_edgecolor(GRID)
            cell.get_text().set_color(INK_MUTED if r == 0 else INK)
            if c == 0:
                cell.get_text().set_horizontalalignment("left")

    fig.suptitle(path.name, x=0.01, ha="left", fontsize=12, color=INK)
    if basemap:
        # The final view limits are only known after layout
        fig.canvas.draw()
        if add_basemap(ax_overview, basemap, lat0, lon0):
            ax_overview.text(0.995, 0.005, BASEMAPS[basemap][1], transform=ax_overview.transAxes, ha="right",
                             va="bottom", fontsize=5, color=INK, zorder=5,
                             bbox={"facecolor": "white", "alpha": 0.75, "edgecolor": "none", "pad": 1})
    if out:
        if centrelines[0] and out.suffix.lower() in VECTOR_FORMATS:
            # Lay out first so the map's final metres-per-point scale is known
            fig.canvas.draw()
            (x0, _), (x1, _) = ax_map.transData.transform([(0, 0), (1, 0)])
            pt_per_m = (x1 - x0) * 72 / fig.dpi
            centrelines[0].set_linewidth(FIXED_CENTRELINE_VECTOR_M * fixed_scale * pt_per_m)
        fig.savefig(out, dpi=150)
        print(f"{path} -> {out}", file=sys.stderr)
    if show:
        plt.show()
    plt.close(fig)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("files", nargs="+", type=Path)
    ap.add_argument("--min-quality", choices=MIN_QUALITY, default="any",
                    help="drop points worse than this (default: any fix)")
    ap.add_argument("--width-scale", type=float, default=1.0, metavar="K",
                    help="corridor half-width = K x sigma_h (default 1, true scale)")
    ap.add_argument("--fixed-x10", "--fixed-10x", dest="fixed_scale", action="store_const", const=10.0,
                    default=1.0, help="draw the RTK fixed corridor and centreline 10x wider")
    ap.add_argument("--fixed-x100", "--fixed-100x", dest="fixed_scale", action="store_const", const=100.0,
                    help="same, 100x wider")
    ap.add_argument("--fixed-scale", dest="fixed_scale", type=float, metavar="K",
                    help="same, with any factor K")
    ap.add_argument("--ellipsoidal", action="store_true",
                    help="elevation profile in ellipsoidal height instead of height above geoid")
    ap.add_argument("--basemap", choices=BASEMAPS,
                    help="aerial imagery under the overview map (geoportal: Poland only; esri: worldwide)")
    ap.add_argument("--show", action="store_true", help="open an interactive window")
    ap.add_argument("--svg", "-svg", action="store_true",
                    help="default output <name>_stats.svg instead of .png (vector, zoomable)")
    ap.add_argument("-o", "--output", type=Path,
                    help="output image, format from extension (single input only; default <name>_stats.png)")
    args = ap.parse_args()

    if args.output and len(args.files) > 1:
        ap.error("--output works with a single input file")
    if not args.show:
        matplotlib.use("Agg")

    for path in args.files:
        points = [p for p in read_points(path)
                  if QUALITY_RANK.get(p["quality"], 0) >= MIN_QUALITY[args.min_quality]]
        if len(points) < 2:
            print(f"{path}: fewer than 2 fixes, skipped", file=sys.stderr)
            continue
        ext = ".svg" if args.svg else ".png"
        out = args.output or (None if args.show else path.with_name(path.stem + "_stats" + ext))
        plot(path, points, out, args.width_scale, args.show, args.ellipsoidal, args.fixed_scale,
             args.basemap)


if __name__ == "__main__":
    main()
