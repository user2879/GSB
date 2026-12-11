#!/usr/bin/env python3
"""Generate a contour batch and an independently computed expected table.

The reference is NumPy based and intentionally separate from the C++ kernel.
It follows docs/FORMAT.md: canonical edge ownership, one exact-corner event per
grid node, and complete suppression of cells containing a missing corner.
"""

from __future__ import annotations

import argparse
import json
import math
from pathlib import Path
from typing import Iterable

import numpy as np


CSV_HEADER = (
    "level_index,level,x,y,cell_row,cell_col,cell_id,edge,direction,"
    "exact_corner\n"
)


def _float_text(value: float) -> str:
    return repr(float(value))


def _write_manifest(
    out_dir: Path,
    *,
    name: str,
    rows: int,
    cols: int,
    missing: float,
    levels: np.ndarray,
    field_mode: str,
    field_name: str,
    tiles: list[tuple[int, int, int, int, str]],
    cell_layout: str,
) -> None:
    lines = [
        "CONTOUR_BATCH 1",
        f"name {name}",
        f"rows {rows}",
        f"cols {cols}",
        f"missing {_missing_text(missing)}",
        f"level_count {len(levels)}",
        "levels levels.f32",
        f"field_mode {field_mode}",
    ]
    if field_mode == "single":
        lines.append(f"field {field_name}")
    else:
        for row0, col0, nrows, ncols, path in tiles:
            lines.append(f"tile {row0} {col0} {nrows} {ncols} {path}")
    lines.extend(
        [
            f"cell_layout {cell_layout}",
            "cell_rows cell_rows.i32",
            "cell_cols cell_cols.i32",
            "cell_ids cell_ids.u64",
            "expected_dir expected",
        ]
    )
    (out_dir / "batch.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")


def _missing_text(missing: float) -> str:
    value = float(missing)
    if math.isnan(value):
        return "nan"
    if math.isinf(value):
        return "inf" if value > 0 else "-inf"
    return repr(value)


def _valid_mask(field: np.ndarray, missing: np.float32) -> np.ndarray:
    invalid = ~np.isfinite(field)
    if not np.isnan(missing):
        invalid |= field == missing
    return ~invalid


def _neighbor_array(
    values: np.ndarray, valid: np.ndarray, row_delta: int, col_delta: int
) -> tuple[np.ndarray, np.ndarray]:
    rows, cols = values.shape
    out_values = np.full(values.shape, np.nan, dtype=np.float64)
    out_valid = np.zeros(values.shape, dtype=bool)
    if row_delta == 0 and col_delta == 1:
        out_values[:, :-1] = values[:, 1:]
        out_valid[:, :-1] = valid[:, 1:]
    elif row_delta == 0 and col_delta == -1:
        out_values[:, 1:] = values[:, :-1]
        out_valid[:, 1:] = valid[:, :-1]
    elif row_delta == 1 and col_delta == 0:
        out_values[:-1, :] = values[1:, :]
        out_valid[:-1, :] = valid[1:, :]
    elif row_delta == -1 and col_delta == 0:
        out_values[1:, :] = values[:-1, :]
        out_valid[1:, :] = valid[:-1, :]
    else:
        raise ValueError("unsupported neighbour")
    return out_values, out_valid


def extract_expected(
    field: np.ndarray,
    levels: np.ndarray,
    cell_ids: np.ndarray,
    missing: np.float32,
) -> tuple[dict[int, list[tuple]], dict]:
    """Return per-input-level ordered events and expected summary fields."""

    field = np.asarray(field, dtype=np.float32)
    levels = np.asarray(levels, dtype=np.float32)
    cell_ids = np.asarray(cell_ids, dtype=np.uint64)
    rows, cols = field.shape
    cell_rows, cell_cols = rows - 1, cols - 1
    if cell_ids.shape != (cell_rows, cell_cols):
        raise ValueError(
            f"cell id shape {cell_ids.shape} does not match {(cell_rows, cell_cols)}"
        )

    valid = _valid_mask(field, np.float32(missing))
    invalid_cell = ~valid
    cell_missing = (
        invalid_cell[:-1, :-1]
        | invalid_cell[1:, :-1]
        | invalid_cell[:-1, 1:]
        | invalid_cell[1:, 1:]
    )

    row_index = np.arange(rows, dtype=np.int64)[:, None]
    col_index = np.arange(cols, dtype=np.int64)[None, :]
    owner_row_full = np.minimum(row_index, rows - 2)
    owner_col_full = np.minimum(col_index, cols - 2)

    # Horizontal edges, including the bottom domain boundary.
    h_v0 = field[:, :-1].astype(np.float64)
    h_v1 = field[:, 1:].astype(np.float64)
    h_rows = np.arange(rows, dtype=np.int64)[:, None]
    h_cols = np.arange(cols - 1, dtype=np.int64)[None, :]
    h_owner_row = np.minimum(h_rows, rows - 2)
    h_owner_missing = cell_missing[h_owner_row, h_cols]
    h_x_den = float(cols - 1)
    h_y_den = float(rows - 1)

    # Vertical edges, including the right domain boundary.
    v_v0 = field[:-1, :].astype(np.float64)
    v_v1 = field[1:, :].astype(np.float64)
    v_rows = np.arange(rows - 1, dtype=np.int64)[:, None]
    v_cols = np.arange(cols, dtype=np.int64)[None, :]
    v_owner_col = np.minimum(v_cols, cols - 2)
    v_owner_missing = cell_missing[v_rows, v_owner_col]

    per_level: dict[int, list[tuple]] = {index: [] for index in range(len(levels))}
    duplicate_count = 0
    seen: dict[int, set[tuple[int, int]]] = {
        index: set() for index in range(len(levels))
    }

    for level_index, level in enumerate(levels):
        level64 = np.float64(level)
        events: list[tuple] = []

        h_d0 = h_v0 - level64
        h_d1 = h_v1 - level64
        h_cross = ((h_d0 < 0.0) & (h_d1 > 0.0)) | ((h_d0 > 0.0) & (h_d1 < 0.0))
        h_mask = h_cross & ~h_owner_missing
        if np.any(h_mask):
            h_r, h_c = np.nonzero(h_mask)
            d0 = h_d0[h_r, h_c]
            d1 = h_d1[h_r, h_c]
            t = d0 / (d0 - d1)
            x = (h_c.astype(np.float64) + t) / h_x_den
            y = h_r.astype(np.float64) / h_y_den
            owner_r = np.minimum(h_r, rows - 2)
            ids = cell_ids[owner_r, h_c]
            for index in range(len(h_r)):
                rr = int(h_r[index])
                cc = int(h_c[index])
                edge = "bottom" if rr == rows - 1 else "top"
                order = 2 if rr == rows - 1 else 0
                events.append(
                    (
                        int(owner_r[index]),
                        cc,
                        order,
                        float(x[index]),
                        float(y[index]),
                        int(ids[index]),
                        edge,
                        -1 if d0[index] > 0.0 else 1,
                        False,
                    )
                )

        v_d0 = v_v0 - level64
        v_d1 = v_v1 - level64
        v_cross = ((v_d0 < 0.0) & (v_d1 > 0.0)) | ((v_d0 > 0.0) & (v_d1 < 0.0))
        v_mask = v_cross & ~v_owner_missing
        if np.any(v_mask):
            v_r, v_c = np.nonzero(v_mask)
            d0 = v_d0[v_r, v_c]
            d1 = v_d1[v_r, v_c]
            t = d0 / (d0 - d1)
            x = v_c.astype(np.float64) / h_x_den
            y = (v_r.astype(np.float64) + t) / h_y_den
            owner_c = np.minimum(v_c, cols - 2)
            ids = cell_ids[v_r, owner_c]
            for index in range(len(v_r)):
                rr = int(v_r[index])
                cc = int(v_c[index])
                edge = "right" if cc == cols - 1 else "left"
                order = 3 if cc == cols - 1 else 1
                events.append(
                    (
                        rr,
                        int(owner_c[index]),
                        order,
                        float(x[index]),
                        float(y[index]),
                        int(ids[index]),
                        edge,
                        -1 if d0[index] > 0.0 else 1,
                        False,
                    )
                )

        exact_mask = valid & (field.astype(np.float64) == level64)
        owner_missing_full = cell_missing[owner_row_full, owner_col_full]
        exact_mask &= ~owner_missing_full
        if np.any(exact_mask):
            right_value, right_valid = _neighbor_array(field, valid, 0, 1)
            left_value, left_valid = _neighbor_array(field, valid, 0, -1)
            down_value, down_valid = _neighbor_array(field, valid, 1, 0)
            up_value, up_valid = _neighbor_array(field, valid, -1, 0)

            right_less = right_valid & (right_value < level64)
            right_greater = right_valid & (right_value > level64)
            left_less = left_valid & (left_value < level64)
            left_greater = left_valid & (left_value > level64)
            down_less = down_valid & (down_value < level64)
            down_greater = down_valid & (down_value > level64)
            up_less = up_valid & (up_value < level64)
            up_greater = up_valid & (up_value > level64)

            has_less = right_less | left_less | down_less | up_less
            has_greater = right_greater | left_greater | down_greater | up_greater
            has_different = has_less | has_greater
            boundary = np.zeros((rows, cols), dtype=bool)
            boundary[0, :] = True
            boundary[-1, :] = True
            boundary[:, 0] = True
            boundary[:, -1] = True
            exact_mask &= (has_less & has_greater) | (boundary & has_different)

            dir_right = np.where(
                right_less, -1, np.where(right_greater, 1, 0)
            ).astype(np.int8)
            dir_left = np.where(left_less, -1, np.where(left_greater, 1, 0)).astype(
                np.int8
            )
            dir_down = np.where(down_less, -1, np.where(down_greater, 1, 0)).astype(
                np.int8
            )
            dir_up = np.where(up_less, -1, np.where(up_greater, 1, 0)).astype(np.int8)
            direction = np.zeros((rows, cols), dtype=np.int8)
            direction = np.where(up_less | up_greater, dir_up, direction)
            direction = np.where(down_less | down_greater, dir_down, direction)
            direction = np.where(left_less | left_greater, dir_left, direction)
            direction = np.where(right_less | right_greater, dir_right, direction)

            e_r, e_c = np.nonzero(exact_mask)
            owner_r = np.minimum(e_r, rows - 2)
            owner_c = np.minimum(e_c, cols - 2)
            ids = cell_ids[owner_r, owner_c]
            for index in range(len(e_r)):
                rr = int(e_r[index])
                cc = int(e_c[index])
                orow = int(owner_r[index])
                ocol = int(owner_c[index])
                if rr == orow and cc == ocol:
                    order = 4
                elif rr == orow + 1 and cc == ocol:
                    order = 5
                elif rr == orow and cc == ocol + 1:
                    order = 6
                else:
                    order = 7
                events.append(
                    (
                        orow,
                        ocol,
                        order,
                        float(cc) / h_x_den,
                        float(rr) / h_y_den,
                        int(ids[index]),
                        "corner",
                        int(direction[rr, cc]),
                        True,
                    )
                )

        events.sort(key=lambda event: (event[0], event[1], event[2]))
        for event in events:
            key = (round(event[3], 14), round(event[4], 14))
            if key in seen[level_index]:
                duplicate_count += 1
            seen[level_index].add(key)
        per_level[level_index] = events

    valid_values = field[valid].astype(np.float64)
    if valid_values.size:
        field_min = float(np.min(valid_values))
        field_max = float(np.max(valid_values))
    else:
        field_min = 0.0
        field_max = 0.0
    flat_levels = []
    if valid_values.size and field_min == field_max:
        flat_levels = [
            index
            for index, level in enumerate(levels)
            if float(level) == field_min
        ]
    level_counts = [len(per_level[index]) for index in range(len(levels))]
    summary = {
        "total_intersections": int(sum(level_counts)),
        "missing_cell_count": int(np.count_nonzero(cell_missing)),
        "duplicate_intersection_count": int(duplicate_count),
        "level_counts": [int(value) for value in level_counts],
        "flat_level_indices": flat_levels,
        "valid_field_min": field_min,
        "valid_field_max": field_max,
    }
    return per_level, summary


def write_batch(
    out_dir: str | Path,
    field: np.ndarray,
    levels: Iterable[float],
    *,
    missing: float = -9999.0,
    name: str | None = None,
    cell_ids: np.ndarray | None = None,
    tile_rows: int = 0,
    tile_cols: int = 0,
    shuffle_cells: bool = False,
    expected: bool = True,
) -> dict:
    out = Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    field = np.asarray(field, dtype=np.float32)
    if field.ndim != 2 or field.shape[0] < 2 or field.shape[1] < 2:
        raise ValueError("field must be a 2-D array of shape at least 2x2")
    levels_array = np.asarray(list(levels), dtype=np.float32)
    if levels_array.size == 0 or levels_array.size > 64:
        raise ValueError("need 1..64 levels")
    if not np.all(np.isfinite(levels_array)):
        raise ValueError("levels must be finite")
    rows, cols = field.shape
    cell_rows, cell_cols = rows - 1, cols - 1
    if cell_ids is None:
        flat = np.arange(cell_rows * cell_cols, dtype=np.uint64) * np.uint64(17)
        flat += np.uint64(100003)
        cell_ids = flat.reshape(cell_rows, cell_cols)
    else:
        cell_ids = np.asarray(cell_ids, dtype=np.uint64)
    if cell_ids.shape != (cell_rows, cell_cols):
        raise ValueError("cell_ids shape does not match cells")

    missing32 = np.float32(missing)
    batch_name = name or out.name
    levels_array.tofile(out / "levels.f32")
    field.tofile(out / "field.f32")

    row_values = np.repeat(np.arange(cell_rows, dtype=np.int32), cell_cols)
    col_values = np.tile(np.arange(cell_cols, dtype=np.int32), cell_rows)
    flat_ids = cell_ids.reshape(-1)
    if shuffle_cells:
        rng = np.random.default_rng(0xC0A700 + rows * 131 + cols)
        order = rng.permutation(cell_rows * cell_cols)
        row_values = row_values[order]
        col_values = col_values[order]
        flat_ids = flat_ids[order]
        cell_layout = "explicit"
    else:
        cell_layout = "row-major"
    row_values.tofile(out / "cell_rows.i32")
    col_values.tofile(out / "cell_cols.i32")
    flat_ids.tofile(out / "cell_ids.u64")

    tiles: list[tuple[int, int, int, int, str]] = []
    if tile_rows > 0 or tile_cols > 0:
        tile_rows = tile_rows or rows
        tile_cols = tile_cols or cols
        field_mode = "tiles"
        for row0 in range(0, rows, tile_rows):
            row1 = min(rows, row0 + tile_rows)
            for col0 in range(0, cols, tile_cols):
                col1 = min(cols, col0 + tile_cols)
                tile_name = f"field_tile_r{row0:04d}_c{col0:04d}.f32"
                field[row0:row1, col0:col1].tofile(out / tile_name)
                tiles.append(
                    (row0, col0, row1 - row0, col1 - col0, tile_name)
                )
        field_name = ""
        if not tiles:
            raise ValueError("tiled batch has no tiles")
    else:
        field_mode = "single"
        field_name = "field.f32"

    _write_manifest(
        out,
        name=batch_name,
        rows=rows,
        cols=cols,
        missing=float(missing32),
        levels=levels_array,
        field_mode=field_mode,
        field_name=field_name,
        tiles=tiles,
        cell_layout=cell_layout,
    )

    per_level, summary = extract_expected(
        field, levels_array, cell_ids, missing32
    )
    if expected:
        expected_dir = out / "expected"
        expected_dir.mkdir(exist_ok=True)
        for level_index in range(len(levels_array)):
            path = expected_dir / f"level_{level_index:03d}.csv"
            level_text = _float_text(levels_array[level_index])
            with path.open("w", encoding="utf-8", newline="") as handle:
                handle.write(CSV_HEADER)
                for event in per_level[level_index]:
                    cell_row, cell_col, _order, x, y, cell_id, edge, direction, exact = event
                    handle.write(
                        f"{level_index},{level_text},{_float_text(x)},{_float_text(y)},"
                        f"{cell_row},{cell_col},{cell_id},{edge},{direction},"
                        f"{1 if exact else 0}\n"
                    )
        summary_out = {
            "batch": batch_name,
            "grid_rows": rows,
            "grid_cols": cols,
            "level_count": int(len(levels_array)),
            **summary,
        }
        (expected_dir / "summary.json").write_text(
            json.dumps(summary_out, indent=2, sort_keys=True) + "\n",
            encoding="utf-8",
        )
    return summary


def smooth_field(rows: int, cols: int, *, seed: int = 0) -> np.ndarray:
    y = np.linspace(0.0, 1.0, rows, dtype=np.float64)[:, None]
    x = np.linspace(0.0, 1.0, cols, dtype=np.float64)[None, :]
    phase = (seed % 17) * 0.031
    field = 0.92 * np.sin(2.0 * np.pi * (x + phase)) * np.cos(
        2.0 * np.pi * (y - phase)
    )
    field += 0.07 * np.sin(2.0 * np.pi * (3.0 * x + 2.0 * y + phase))
    return field.astype(np.float32)


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output")
    parser.add_argument("--rows", type=int, default=64)
    parser.add_argument("--cols", type=int, default=64)
    parser.add_argument(
        "--levels",
        default="-0.75,-0.25,0.25,0.75",
        help="comma-separated levels",
    )
    parser.add_argument("--missing", type=float, default=-9999.0)
    parser.add_argument("--seed", type=int, default=0)
    parser.add_argument("--tile-rows", type=int, default=0)
    parser.add_argument("--tile-cols", type=int, default=0)
    parser.add_argument("--shuffle-cells", action="store_true")
    parser.add_argument(
        "--scenario", choices=("smooth", "flat"), default="smooth"
    )
    parser.add_argument("--name", default="")
    return parser


def main() -> int:
    args = build_parser().parse_args()
    levels = [float(item) for item in args.levels.split(",") if item]
    if args.scenario == "flat":
        field = np.full(
            (args.rows, args.cols), np.float32(levels[0]), dtype=np.float32
        )
    else:
        field = smooth_field(args.rows, args.cols, seed=args.seed)
    summary = write_batch(
        args.output,
        field,
        levels,
        missing=args.missing,
        name=args.name or None,
        tile_rows=args.tile_rows,
        tile_cols=args.tile_cols,
        shuffle_cells=args.shuffle_cells,
    )
    print(json.dumps(summary, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
