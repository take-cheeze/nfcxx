#!/bin/bash
# scripts/mrb.rb runs the native mrbbc builds of the scripts (scripts/nfcxx-mrbbc.rb, SCRIPTS); see run.rb.   bash tests/mrb-mrbbc/run.sh
here=$(cd "$(dirname "$0")" && pwd -P)
exec "${RUBY:-ruby}" "$here/run.rb"
