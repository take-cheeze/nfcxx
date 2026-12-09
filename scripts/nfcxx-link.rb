#!/usr/bin/env ruby
# nfcxx's link steps, ported from the bash in nfcxx (stage 4 of docs/notes/driver-port-plan.md): link_records_rm and
# eccp_cleanup. The bash functions stay, as one-line calls of this script. Checked against the bash originals by
# tests/nfcxx-link/run.sh (tests/nfcxx-link/oracle.sh holds them verbatim).
#
#   ruby scripts/nfcxx-link.rb records-rm -- FILE...
#       link_records_rm: for each FILE that ends in .o, removes the <stem>.ii beside it (rm -f "${f%.o}.ii"). nfcxx runs under
#       set -e, so the first rm that fails ends the step with its status (a <stem>.ii that is a directory, or that cannot be
#       removed, or a name that rm reads as an option: rm's message, status 1). A FILE that does not end in .o is skipped.
#
#   ruby scripts/nfcxx-link.rb cleanup KEEP ECCP_DIR CUDATMP CTMP
#       eccp_cleanup's removals (rm -rf), for the EXIT trap: ECCP_DIR is removed when KEEP is 0 (keep_intermediates off); CUDATMP
#       and CTMP are always removed. An empty argument is an unset variable. The trace is finished by the bash (trace.sh).
#
#   ruby scripts/nfcxx-link.rb compile-clean OUT SRC...
#       compile_clean, before a -c compile: rm -f <stem>.ii <stem>.ti for each source (NfcxxLink.compile_clean).
#
# Both print rm's messages on standard error ("rm: ..."), as the bash's rm does. Exit status: as the bash's (see each step).
# The steps are in nfcxx-link-core.rb; the driver runs the compiled helper build/mrbbc-scripts/nfcxx-link (the same core
# with nfcxx-link-main.rb, scripts/nfcxx-mrbbc.rb) in place of this script when it is built and fresh.

require_relative "nfcxx-link-core"

exit NfcxxLink.main(ARGV) if $PROGRAM_NAME == __FILE__
