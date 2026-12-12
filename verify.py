#!/usr/bin/env python3
"""Repository-level acceptance entry point."""

from __future__ import annotations

import runpy
import sys
from pathlib import Path


if __name__ == "__main__":
    script = Path(__file__).resolve().parent / "tools" / "acceptance.py"
    sys.argv[0] = str(script)
    runpy.run_path(str(script), run_name="__main__")
