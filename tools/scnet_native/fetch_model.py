#!/usr/bin/env python3
"""Compatibility entrypoint; the production engine owns its pinned model."""
from pathlib import Path
import runpy

runpy.run_path(str(Path(__file__).resolve().parents[2] / "plugins/stemdeck/native/fetch_model.py"), run_name="__main__")
