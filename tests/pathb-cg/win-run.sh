#!/bin/bash
# Runs a Windows program under Wine with a minimal environment, and its output without the carriage returns.
#   WINEPREFIX=DIR win-run.sh PROGRAM [ARG ...]
wine=$(command -v wine || command -v wine64 || echo /usr/lib/wine/wine64)
env -i PATH=/usr/local/bin:/usr/bin:/bin HOME="$WINEPREFIX" WINEPREFIX="$WINEPREFIX" WINEDEBUG=-all "$wine" "$@" < /dev/null | tr -d '\r'
exit "${PIPESTATUS[0]}"
