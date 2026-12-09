# source me: XRT + the IRON (mlir-aie 1.4.3) venv; LD_PRELOAD drops MAP_LOCKED when RLIMIT_MEMLOCK is small (see README)
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
export PATH=/opt/xilinx/xrt/bin:$HOME/iron-1.4.3-py312-venv/bin:$PATH
export PYTHONPATH=/opt/xilinx/xrt/python:$HERE:$HERE/../hexagon-llm/common
export LD_LIBRARY_PATH=/opt/xilinx/xrt/lib
[ -f "$HERE/nolock.so" ] || gcc -O2 -shared -fPIC -o "$HERE/nolock.so" "$HERE/nolock.c" -ldl
[ "$(ulimit -l)" = unlimited ] || export LD_PRELOAD=$HERE/nolock.so
PY=$HOME/iron-1.4.3-py312-venv/bin/python
