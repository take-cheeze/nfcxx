# $? (the status of the last child process waited for) is nil before the first one, as CRuby's (and always without the host:
# the child processes are the libuv runtime's, tests/bc2cpp/mrbbc_uv.rb).
s = $?
[s, $?.nil?, $?.to_s]
