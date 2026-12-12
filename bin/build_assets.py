#!/usr/bin/env python3
"""Build the fixed model and the deterministic corpus profiles.

The corpus profiles stand in for the project-supplied fixed corpus: every
byte is regenerated from a fixed seed, including anomalies and
retransmissions, and the reference lists are produced with the single-window
inference path (identical math, batch_size == 1).
"""

import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)

from spectral.corpus import generate_profile
from spectral.frozen_model import build_frozen_model, save_model

PROFILES = (
    {"name": "small", "seed": 310001, "n_windows": 3000, "n_stations": 8},
    {"name": "large", "seed": 310002, "n_windows": 12000, "n_stations": 24},
)


def main():
    data_dir = os.path.join(ROOT, "data")
    model_path = os.path.join(data_dir, "frozen_model.npz")
    save_model(build_frozen_model(), model_path)

    for spec in PROFILES:
        profile_dir = os.path.join(data_dir, spec["name"])
        meta = generate_profile(
            profile_dir,
            seed=spec["seed"],
            n_windows=spec["n_windows"],
            n_stations=spec["n_stations"],
        )
        print(f"built {spec['name']}: {meta}")
    print(f"model: {model_path}")


if __name__ == "__main__":
    main()
