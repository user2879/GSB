#!/usr/bin/env python3
"""Build the fixed model plus small-quality and large-throughput profiles."""

import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)

from portgrad.assets import (LARGE_CONFIG, SMALL_CONFIG, build_model,
                             build_profile)


def main():
    data = os.path.join(ROOT, "data")
    model = build_model(os.path.join(data, "frozen_model.npz"))
    build_profile(os.path.join(data, "quality"), model, SMALL_CONFIG, 75001)
    build_profile(os.path.join(data, "large"), model, LARGE_CONFIG, 75002)
    print("assets written under", data)


if __name__ == "__main__":
    main()
