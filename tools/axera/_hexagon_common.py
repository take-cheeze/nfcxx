"""The PLaMo 3 / LLM reference modules live in ../hexagon-llm/common, shared with the Hexagon, XDNA and Intel NPU
builds. Each stub here (llm_reference.py, plamo3_*.py) loads the shared file under its own name, so the Axera scripts
and tests keep importing them by bare name."""

import importlib.util
import os
import sys

COMMON = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "hexagon-llm", "common")


def load(name):
    spec = importlib.util.spec_from_file_location(name, os.path.join(COMMON, name + ".py"))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod
