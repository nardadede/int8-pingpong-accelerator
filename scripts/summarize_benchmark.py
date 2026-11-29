"""Render the longest measured vector's buffer comparison as an SVG."""

import argparse
import csv
import math
from pathlib import Path


MODES = {"single": "Single buffer", "pingpong": "Ping-pong"}
COUNTERS = ("cycles", "mac_cycles", "wait_cycles", "overlap_cycles")


def read_samples(path):
    samples = {}
    numeric_fields = ("length", "latency", *COUNTERS)
    with path.open(encoding="utf-8-sig", newline="") as source:
        rows = csv.DictReader(source)
        required = {"mode", *numeric_fields}
        missing = required - set(rows.fieldnames or ())
        if missing:
            raise ValueError(f"missing CSV columns: {', '.join(sorted(missing))}")
        for row in rows:
            try:
                values = {name: int(row[name]) for name in numeric_fields}
            except (TypeError, ValueError) as error:
                raise ValueError(f"line {rows.line_num} has a missing or non-integer value") from error
            length, latency = values["length"], values["latency"]
            mode = row["mode"]
            if mode not in MODES:
                raise ValueError(f"line {rows.line_num} has an unknown buffer mode: {mode!r}")
            if latency < 1 or min(values.values()) < 0:
                raise ValueError(f"line {rows.line_num} has an invalid length, latency or counter")
            if (
                values["mac_cycles"] != length
                or values["cycles"] != values["mac_cycles"] + values["wait_cycles"]
                or values["overlap_cycles"] > values["mac_cycles"]
            ):
                raise ValueError(f"line {rows.line_num} has inconsistent cycle accounting")
            pair = samples.setdefault((length, latency), {})
            if mode in pair:
                raise ValueError(f"duplicate {mode} row for length {length}, latency {latency}")
            pair[mode] = values

    if not samples:
        raise ValueError("CSV contains no benchmark samples")
    for (length, latency), pair in samples.items():
        missing = MODES.keys() - pair.keys()
        if missing:
            raise ValueError(f"missing {missing.pop()} row for length {length}, latency {latency}")
    return samples


def draw_panel(groups, metric, title, x, width):
    top, bottom = 154, 378
    left, right = 62, width - 8
    group_width = (right - left) / len(groups)
    maximum = max(values[metric] for _, pair in groups for values in pair.values())
    raw_step = max(1, math.ceil(maximum * 1.1 / 4))
    magnitude = 10 ** (len(str(raw_step)) - 1)
    tick_factors = (1, 2, 3, 4, 5, 6, 8, 10)
    step = next(magnitude * factor for factor in tick_factors if magnitude * factor >= raw_step)
    scale = (bottom - top) / (4 * step)
    parts = [
        f'<g transform="translate({x} 0)">',
        f'<text class="panel-title" x="{left}" y="123">{title}</text>',
        f'<text class="tick" x="{left}" y="142">Clock cycles</text>',
    ]
    for value in range(0, 4 * step + 1, step):
        y = bottom - value * scale
        parts.extend([
            f'<line x1="{left}" y1="{y:.2f}" x2="{right}" y2="{y:.2f}"/>',
            f'<text class="tick" x="{left - 9}" y="{y + 4:.2f}" text-anchor="end">{value}</text>',
        ])
    for index, (latency, pair) in enumerate(groups):
        center = left + (index + 0.5) * group_width
        for mode, offset in zip(MODES, (-24, 24)):
            value = pair[mode][metric]
            height = value * scale
            bar_x, y = center + offset, bottom - height
            parts.extend([
                f'<rect class="{mode}" x="{bar_x - 18:.2f}" y="{y:.2f}" width="36" height="{height:.2f}" rx="2"/>',
                f'<text class="value {mode}" x="{bar_x:.2f}" y="{y - 7:.2f}" text-anchor="middle">{value}</text>',
            ])
        parts.append(f'<text class="tick" x="{center:.2f}" y="401" text-anchor="middle">{latency}</text>')
    parts.append(
        f'<text class="tick" x="{(left + right) / 2:.2f}" y="430" text-anchor="middle">'
        'Configured memory latency (cycles)</text></g>'
    )
    return "\n".join(parts)


def render_svg(samples):
    length = max(length for length, _ in samples)
    groups = sorted((latency, pair) for (size, latency), pair in samples.items() if size == length)
    panel_width = max(430, 72 + 92 * len(groups))
    width = 2 * panel_width + 76
    panels = "\n".join((
        draw_panel(groups, "cycles", "Total cycles", 20, panel_width),
        draw_panel(groups, "wait_cycles", "Wait cycles", 54 + panel_width, panel_width),
    ))
    return f'''<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="466"
     viewBox="0 0 {width} 466" role="img" aria-labelledby="title description">
  <title id="title">INT8 dot product buffer comparison</title>
  <desc id="description">Total and wait cycles by memory latency for a vector of {length} elements.</desc>
  <style>
    text {{ fill: #17253a; font-family: system-ui, sans-serif; font-size: 14px; }}
    .title {{ font-size: 30px; font-weight: 700; }}
    .panel-title {{ font-size: 18px; font-weight: 650; }}
    .tick {{ fill: #45546a; }}
    .value {{ font-size: 12px; font-weight: 650; }}
    .single {{ fill: #2155a3; }}
    .pingpong {{ fill: #a44912; }}
    line {{ stroke: #d7e0e9; }}
  </style>
  <rect width="{width}" height="466" fill="#fff"/>
  <text class="title" x="40" y="47">INT8 dot product buffer comparison</text>
  <text class="tick" x="40" y="73">{length} elements per vector</text>
  <rect class="single" x="{width - 293}" y="62" width="13" height="13" rx="2"/>
  <text x="{width - 271}" y="73">{MODES['single']}</text>
  <rect class="pingpong" x="{width - 158}" y="62" width="13" height="13" rx="2"/>
  <text x="{width - 136}" y="73">{MODES['pingpong']}</text>
  {panels}
  <text class="tick" x="40" y="454">Each panel uses its own vertical scale.</text>
</svg>
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", type=Path, help="input benchmark CSV")
    parser.add_argument("svg", type=Path, help="output SVG file")
    args = parser.parse_args()
    try:
        if args.csv.resolve() == args.svg.resolve():
            raise ValueError("input and output paths must differ")
        args.svg.write_bytes(render_svg(read_samples(args.csv)).encode("utf-8"))
    except (OSError, csv.Error, ValueError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
