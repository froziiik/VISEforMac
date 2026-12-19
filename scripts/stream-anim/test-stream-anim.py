#!/usr/bin/env python3
"""Run the repository's stream animation suite from the tool directory."""

import pathlib
import runpy

if __name__ == "__main__":
    runpy.run_path(str(pathlib.Path(__file__).resolve().parents[1] / "test-stream-anim.py"), run_name="__main__")
