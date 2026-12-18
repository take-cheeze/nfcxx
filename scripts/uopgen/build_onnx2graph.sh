#!/usr/bin/env bash
# Builds build/onnx2graph (or $1): see build_tool.sh.
exec "$(dirname "$0")/build_tool.sh" onnx2graph "${1:-build/onnx2graph}"
