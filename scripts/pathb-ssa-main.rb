# The native build's entry (scripts/nfcxx-mrbbc.rb, MRB_SCRIPT_LIST): the mrbbc build supplies pathb-ssa.rb first, whose own
# `if $0 == __FILE__` main does not run there, and the status is the entry's last expression (as `exit(rc) if rc != 0` under
# CRuby).
main(ARGV)
