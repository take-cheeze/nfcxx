# frozen_string_literal: true
# The entry of the native mrbc_rb (bin/mrbc_rb without its `gem 'prism'`: the executable has its Prism built in). The value
# of the last expression is the process status (MRBBC_RETURN_STATUS).
MrbcRb::Cli.run(ARGV)
