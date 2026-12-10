#!/usr/bin/env bash
# Regenerates tests/nfcast-py/cases/*.out with CPython (the reference nfcast-py is compared with). The committed outputs come
# from CPython 3.14: error messages differ between versions, so use PYTHON=/path/to/python3.14 when the default is older.
# Run it only after checking by hand that a changed output is an intended one.
cd "$(dirname "$0")/cases"
py=${PYTHON:-python3}
"$py" -c 'import sys; sys.exit(0 if sys.version_info[:2] == (3, 14) else 1)' || { echo "regen: $py is not CPython 3.14" >&2; exit 1; }
for f in *.py; do
  "$py" -I -W ignore "$f" > "${f%.py}.out" || { echo "regen: $f failed under CPython" >&2; exit 1; }
  echo "wrote ${f%.py}.out"
done
