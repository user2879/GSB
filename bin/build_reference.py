#!/usr/bin/env python3
"""Build the monitor station's independent single-window reference lists."""

import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)

from portgrad.reference import build_reference


def main():
    model = os.path.join(ROOT, "data", "frozen_model.npz")
    for profile in ("quality", "large"):
        destination = build_reference(
            os.path.join(ROOT, "data", profile), model)
        print("reference written to", destination)


if __name__ == "__main__":
    main()
