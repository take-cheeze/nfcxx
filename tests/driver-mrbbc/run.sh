#!/bin/bash
# The driver runs its compiled helpers when they are built (scripts/nfcxx-mrbbc.rb); see run.rb.   bash tests/driver-mrbbc/run.sh
here=$(cd "$(dirname "$0")" && pwd -P)
exec "${RUBY:-ruby}" "$here/run.rb"
