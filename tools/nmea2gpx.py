#!/usr/bin/env python3
"""Convert track files recorded by the ESP32 RTK logger (raw NMEA) to GPX or CSV.

Examples:
    nmea2gpx.py 20261010_221300.nmea                 # -> 20261010_221300.gpx, all fixes
    nmea2gpx.py --min-quality fixed track.nmea       # RTK fixed points only
    nmea2gpx.py --csv track.nmea                     # CSV with accuracy columns
"""

import argparse
import csv
import datetime as dt
import sys
from pathlib import Path
from xml.sax.saxutils import escape

QUALITY_NAMES = {0: "none", 1: "gps", 2: "dgps", 3: "pps", 4: "rtk-fixed", 5: "rtk-float", 6: "dr"}
# Ranking used by --min-quality: higher is better
QUALITY_RANK = {0: 0, 6: 1, 1: 2, 3: 2, 2: 3, 5: 4, 4: 5}
MIN_QUALITY = {"any": 1, "gps": 2, "dgps": 3, "float": 4, "fixed": 5}


def checksum_ok(line):
    if not line.startswith("$") or "*" not in line:
        return False
    body, _, cs = line[1:].partition("*")
    calc = 0
    for c in body:
        calc ^= ord(c)
    try:
        return calc == int(cs[:2], 16)
    except ValueError:
        return False


def coord(value, hemi):
    if not value or not hemi:
        return None
    v = float(value)
    deg = int(v // 100)
    d = deg + (v - deg * 100) / 60.0
    return -d if hemi in "SW" else d


def parse_time(field):
    if len(field) < 6:
        return None
    return dt.time(int(field[0:2]), int(field[2:4]), int(float(field[4:])),
                   int(round((float(field[4:]) % 1) * 1e6)) % 1000000)


def to_float(s):
    return float(s) if s else None


def read_points(path):
    """Returns one dict per GGA epoch, merged with the RMC date and position errors of the same epoch.

    Errors come from GST or, on LC29H(DA) which has no GST, from Quectel $PQTMEPE (north, east,
    down). Either may come after GGA within an epoch, so errors are joined by timestamp at the end.
    PQTMEPE carries no time, so it is assigned to the epoch of the last timestamped sentence.
    """
    date = first_date = None
    epoch = None
    gst = {}
    points = []
    with open(path, "r", errors="replace") as f:
        for raw in f:
            line = raw.strip()
            if not checksum_ok(line):
                continue
            fields = line[1:line.index("*")].split(",")
            if fields[0] == "PQTMEPE":
                if epoch and len(fields) > 4 and fields[1] == "2":
                    gst[epoch] = (to_float(fields[2]), to_float(fields[3]), to_float(fields[4]))
                continue
            kind = fields[0][2:]
            if kind in ("RMC", "GGA") and len(fields) > 1:
                epoch = fields[1]

            if kind == "RMC" and len(fields) > 9 and len(fields[9]) == 6 and int(fields[9][4:6]) < 80:
                # yy >= 80 is 19yy: the LC29H reports 060180 (1980-01-06) until it knows the date
                d = fields[9]
                date = dt.date(2000 + int(d[4:6]), int(d[2:4]), int(d[0:2]))
                first_date = first_date or date
            elif kind == "GST" and len(fields) > 8:
                gst[fields[1]] = (to_float(fields[6]), to_float(fields[7]), to_float(fields[8]))
            elif kind == "GGA" and len(fields) > 9:
                lat, lon = coord(fields[2], fields[3]), coord(fields[4], fields[5])
                quality = int(fields[6] or 0)
                if lat is None or lon is None or quality == 0:
                    continue
                t = parse_time(fields[1])
                alt = to_float(fields[9])
                sep = to_float(fields[11]) if len(fields) > 11 else None
                points.append({
                    "key": fields[1],
                    "day": date,
                    "t": t,
                    "lat": lat,
                    "lon": lon,
                    "alt_msl": alt,
                    "alt_ellipsoid": alt + sep if alt is not None and sep is not None else None,
                    "quality": quality,
                    "sats": int(fields[7] or 0),
                    "hdop": to_float(fields[8]),
                    "diff_age": to_float(fields[13]) if len(fields) > 13 else None,
                })

    for p in points:
        # Epochs logged before the first RMC take its date
        day, t = p.pop("day") or first_date, p.pop("t")
        p["time"] = dt.datetime.combine(day, t, dt.timezone.utc) if day and t else None
        p["sd_lat"], p["sd_lon"], p["sd_alt"] = gst.get(p.pop("key"), (None, None, None))
    return points


def write_gpx(points, out, name, ellipsoidal):
    out.write('<?xml version="1.0" encoding="UTF-8"?>\n')
    out.write('<gpx version="1.1" creator="esp32-rtk nmea2gpx" xmlns="http://www.topografix.com/GPX/1/1">\n')
    out.write(f"  <trk>\n    <name>{escape(name)}</name>\n    <trkseg>\n")
    for p in points:
        out.write(f'      <trkpt lat="{p["lat"]:.9f}" lon="{p["lon"]:.9f}">\n')
        ele = p["alt_ellipsoid"] if ellipsoidal else p["alt_msl"]
        if ele is not None:
            out.write(f"        <ele>{ele:.3f}</ele>\n")
        if p["time"]:
            out.write(f'        <time>{p["time"].strftime("%Y-%m-%dT%H:%M:%S.%f")[:-4]}Z</time>\n')
        out.write(f'        <fix>{"dgps" if p["quality"] in (2, 4, 5) else "3d"}</fix>\n')
        out.write(f'        <sat>{p["sats"]}</sat>\n')
        if p["hdop"] is not None:
            out.write(f'        <hdop>{p["hdop"]:.2f}</hdop>\n')
        if p["diff_age"] is not None:
            out.write(f'        <ageofdgpsdata>{p["diff_age"]:.1f}</ageofdgpsdata>\n')
        out.write(f'        <desc>{QUALITY_NAMES.get(p["quality"], p["quality"])}</desc>\n')
        out.write("      </trkpt>\n")
    out.write("    </trkseg>\n  </trk>\n</gpx>\n")


def write_csv(points, out):
    cols = ["time", "lat", "lon", "alt_msl", "alt_ellipsoid", "quality", "sats", "hdop",
            "diff_age", "sd_lat", "sd_lon", "sd_alt"]
    w = csv.DictWriter(out, fieldnames=cols)
    w.writeheader()
    for p in points:
        row = dict(p)
        row["time"] = p["time"].isoformat() if p["time"] else ""
        row["lat"] = f'{p["lat"]:.9f}'
        row["lon"] = f'{p["lon"]:.9f}'
        w.writerow(row)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("files", nargs="+", type=Path)
    ap.add_argument("--min-quality", choices=MIN_QUALITY, default="any",
                    help="drop points worse than this (default: any fix)")
    ap.add_argument("--csv", action="store_true", help="write CSV instead of GPX")
    ap.add_argument("--ellipsoidal", action="store_true",
                    help="GPX <ele> = ellipsoidal height instead of height above geoid")
    ap.add_argument("-o", "--output", type=Path, help="output file (single input only)")
    args = ap.parse_args()

    if args.output and len(args.files) > 1:
        ap.error("--output works with a single input file")

    for path in args.files:
        points = [p for p in read_points(path)
                  if QUALITY_RANK.get(p["quality"], 0) >= MIN_QUALITY[args.min_quality]]
        dest = args.output or path.with_suffix(".csv" if args.csv else ".gpx")
        with open(dest, "w", newline="") as out:
            if args.csv:
                write_csv(points, out)
            else:
                write_gpx(points, out, path.stem, args.ellipsoidal)
        fixed = sum(1 for p in points if p["quality"] == 4)
        print(f"{path} -> {dest}: {len(points)} points ({fixed} RTK fixed)", file=sys.stderr)


if __name__ == "__main__":
    main()
