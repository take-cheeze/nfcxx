# The native build's entry (scripts/nfcxx-mrbbc.rb, OPT_IN_SCRIPT_LIST): nfld.rb's own `if $PROGRAM_NAME == __FILE__` does not
# run there, and the status is this expression.
Nfld.main(ARGV)
