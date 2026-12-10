#!/usr/bin/env python3
"""Generate deterministic bridge-grid conversion fixtures.

The generated reference file is intentionally computed with an independent
scalar implementation of trilinear interpolation and one-step extrapolation.
It is only a local verification oracle, not the kernel implementation.
"""

from __future__ import annotations

import argparse
import bisect
import json
import math
import os
import random
from pathlib import Path


def make_axis(count: int, low: float, high: float, phase: float) -> list[float]:
    if count < 2:
        raise SystemExit("each axis needs at least two nodes")
    step = (high - low) / (count - 1)
    nodes = [low + i * step for i in range(count)]
    for i in range(1, count - 1):
        nodes[i] += 0.17 * step * math.sin(phase + 1.31 * i)
    for i in range(1, count):
        if nodes[i] <= nodes[i - 1]:
            nodes[i] = nodes[i - 1] + step * 1e-4
    return nodes


def coefficient(x: float, y: float, z: float, axes: list[list[float]]) -> float:
    tx = (x - axes[0][0]) / (axes[0][-1] - axes[0][0])
    ty = (y - axes[1][0]) / (axes[1][-1] - axes[1][0])
    tz = (z - axes[2][0]) / (axes[2][-1] - axes[2][0])
    return (
        0.80
        + 0.25 * tx
        + 0.15 * ty
        - 0.20 * tz
        + 0.020 * tx * ty
        - 0.010 * tx * tz
        + 0.005 * ty * tz
    )


def locate(nodes: list[float], value: float):
    if not math.isfinite(value):
        return None
    first = nodes[0]
    last = nodes[-1]
    if value < first:
        step = nodes[1] - nodes[0]
        distance = first - value
        if distance > step:
            return None
        return 0, -distance / step
    if value > last:
        step = nodes[-1] - nodes[-2]
        distance = value - last
        if distance > step:
            return None
        return len(nodes) - 2, 1.0 + distance / step
    if value == last:
        return len(nodes) - 2, 1.0
    index = bisect.bisect_right(nodes, value) - 1
    index = min(max(index, 0), len(nodes) - 2)
    return index, (value - nodes[index]) / (nodes[index + 1] - nodes[index])


def expected_value(values, axes, x: float, y: float, z: float):
    lx = locate(axes[0], x)
    ly = locate(axes[1], y)
    lz = locate(axes[2], z)
    if lx is None or ly is None or lz is None:
        return None
    ix, tx = lx
    iy, ty = ly
    iz, tz = lz
    ny = len(axes[1])
    nz = len(axes[2])
    base = (ix * ny + iy) * nz + iz
    v000 = values[base]
    v001 = values[base + 1]
    v010 = values[base + nz]
    v011 = values[base + nz + 1]
    sx = ny * nz
    v100 = values[base + sx]
    v101 = values[base + sx + 1]
    v110 = values[base + sx + nz]
    v111 = values[base + sx + nz + 1]
    c00 = v000 + tz * (v001 - v000)
    c01 = v010 + tz * (v011 - v010)
    c10 = v100 + tz * (v101 - v100)
    c11 = v110 + tz * (v111 - v110)
    c0 = c00 + ty * (c01 - c00)
    c1 = c10 + ty * (c11 - c10)
    return c0 + tx * (c1 - c0)


def make_point(rng: random.Random, axes: list[list[float]], category: int):
    def random_in(nodes):
        return rng.uniform(nodes[0], nodes[-1])

    if category == 0:  # interior
        return random_in(axes[0]), random_in(axes[1]), random_in(axes[2])
    if category == 1:  # exact grid node / corner
        return rng.choice(axes[0]), rng.choice(axes[1]), rng.choice(axes[2])
    if category == 2:  # one coordinate exactly on a node plane
        axis = rng.randrange(3)
        value = rng.choice(axes[axis])
        point = [random_in(axes[0]), random_in(axes[1]), random_in(axes[2])]
        point[axis] = value
        return tuple(point)
    if category == 3:  # within one local step outside
        axis = rng.randrange(3)
        side = rng.randrange(2)
        point = [random_in(axes[0]), random_in(axes[1]), random_in(axes[2])]
        if side == 0:
            step = axes[axis][1] - axes[axis][0]
            distance = rng.random() * step
            point[axis] = axes[axis][0] - distance
        else:
            step = axes[axis][-1] - axes[axis][-2]
            distance = rng.random() * step
            point[axis] = axes[axis][-1] + distance
        return tuple(point)
    # more than one step outside
    axis = rng.randrange(3)
    side = rng.randrange(2)
    point = [random_in(axes[0]), random_in(axes[1]), random_in(axes[2])]
    if side == 0:
        step = axes[axis][1] - axes[axis][0]
        point[axis] = axes[axis][0] - step * rng.uniform(1.001, 2.0)
    else:
        step = axes[axis][-1] - axes[axis][-2]
        point[axis] = axes[axis][-1] + step * rng.uniform(1.001, 2.0)
    return tuple(point)


def write_fixture(args) -> None:
    out = Path(args.out_dir)
    out.mkdir(parents=True, exist_ok=True)
    rng = random.Random(args.seed)
    axes = [
        make_axis(args.temperature_nodes, 4.0, 44.0, 0.2),
        make_axis(args.traffic_nodes, 0.0, 2200.0, 1.1),
        make_axis(args.age_nodes, 0.0, 32.0, 2.0),
    ]
    values = []
    for x in axes[0]:
        for y in axes[1]:
            for z in axes[2]:
                values.append(coefficient(x, y, z, axes))

    grid_path = out / "grid.csv"
    with grid_path.open("w", encoding="utf-8", newline="\n") as grid:
        grid.write("temperature,traffic,age,coefficient\n")
        index = 0
        for x in axes[0]:
            for y in axes[1]:
                for z in axes[2]:
                    grid.write(f"{x:.17g},{y:.17g},{z:.17g},{values[index]:.17g}\n")
                    index += 1

    query_path = out / "queries.csv"
    reference_path = out / "reference.csv"
    categories = [0] * 82 + [1] * 4 + [2] * 7 + [3] * 5 + [4] * 2
    points_per_batch = args.points
    with query_path.open("w", encoding="utf-8", newline="\n") as queries, \
            reference_path.open("w", encoding="utf-8", newline="\n") as refs:
        queries.write("batch,point_index,temperature,traffic,age\n")
        refs.write("batch,point_index,reference\n")
        for batch_index in range(args.batches):
            batch_id = f"B{batch_index + 1:03d}"
            for point_index in range(points_per_batch):
                category = rng.choice(categories)
                x, y, z = make_point(rng, axes, category)
                queries.write(
                    f"{batch_id},{point_index},{x:.17g},{y:.17g},{z:.17g}\n"
                )
                expected = expected_value(values, axes, x, y, z)
                if expected is None:
                    refs.write(f"{batch_id},{point_index},na\n")
                else:
                    refs.write(f"{batch_id},{point_index},{expected:.17g}\n")

    config = {
        "temperature_nodes": [max(2, args.temperature_nodes - 4), args.temperature_nodes],
        "traffic_nodes": [max(2, args.traffic_nodes - 3), args.traffic_nodes],
        "age_nodes": [max(2, args.age_nodes - 2), args.age_nodes],
        "batch_points": [min(args.points, 1), args.points],
        "batch_count": [1, max(20, args.batches)],
        "overlimit_cap": args.overlimit_cap,
        "tight_tolerance": 1e-6,
        "loose_tolerance": 1e-3,
        "tight_ratio": 0.999,
        "p95_limit_ms": 180,
        "rss_tier_a_mib": 200,
        "rss_tier_b_mib": 340,
        "max_increment_mib": 64,
    }
    (out / "config.json").write_text(
        json.dumps(config, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )
    print(
        f"wrote {out}: grid={len(values)} nodes, "
        f"{args.batches} batches x {args.points} points"
    )


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out-dir", required=True)
    parser.add_argument("--temperature-nodes", type=int, default=16)
    parser.add_argument("--traffic-nodes", type=int, default=12)
    parser.add_argument("--age-nodes", type=int, default=8)
    parser.add_argument("--batches", type=int, default=3)
    parser.add_argument("--points", type=int, default=200)
    parser.add_argument("--seed", type=int, default=20261211)
    parser.add_argument("--overlimit-cap", type=int, default=256)
    write_fixture(parser.parse_args())


if __name__ == "__main__":
    main()
