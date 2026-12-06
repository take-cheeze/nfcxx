#!/usr/bin/env python3
"""uopgen: nfcuop's kernel generator as a script (docs/notes/uop-kernel-script.md).

Reads a UOp graph as nfcuop::graph_json writes it on stdin and writes the C program in render_script's line protocol on stdout:

    kernels 3
    vector_kernels 1
    temporaries 1
    arena_bytes 256
    kernel ADD int32[4,64] [hvx]
    ...
    source
    /* the C source */

  --target=host|hexagon   render_c's program, or render_hexagon's (freestanding, HVX vectors)
  --tile=N                hexagon: register tiling of vector reductions, N output rows at once (default 1: none)
  --no-vector             hexagon: no HVX vectors
  --c                     write only the C source (to look at it)

A graph the generator refuses (a libm function on Hexagon, say) is exit status 1 with the reason on stderr.
"""
import argparse
import os
import sys

sys.dont_write_bytecode = True   # no __pycache__ in the source tree (tests/uop/run.sh hashes scripts/)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from graph import Graph  # noqa: E402
from render import Renderer, RenderError  # noqa: E402


def main(argv):
    ap = argparse.ArgumentParser(description="nfcuop kernel generator")
    ap.add_argument("--target", choices=("host", "hexagon"), default="host")
    ap.add_argument("--tile", type=int, default=1)
    ap.add_argument("--no-vector", action="store_true")
    ap.add_argument("--c", action="store_true")
    ap.add_argument("graph", nargs="?", help="the graph JSON (default: stdin)")
    a = ap.parse_args(argv)
    try:
        if a.graph:
            with open(a.graph) as f:
                g = Graph.load(f)
        else:
            g = Graph.load(sys.stdin)
        r = Renderer(g, target=a.target, tile=a.tile, vector=not a.no_vector).run()
    except (RenderError, ValueError, KeyError) as e:
        sys.stderr.write("uopgen: %s\n" % e)
        return 1
    out = sys.stdout
    if not a.c:
        out.write("kernels %d\nvector_kernels %d\ntemporaries %d\narena_bytes %d\n" % (r.kernels, r.vector_kernels, r.temporaries, r.arena_bytes))
        for k in r.kernel_names:
            out.write("kernel %s\n" % k)
        out.write("source\n")
    out.write(r.source)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
