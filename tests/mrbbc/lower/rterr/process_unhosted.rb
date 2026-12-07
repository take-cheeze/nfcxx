# Kernel#system, spawn and backticks, Process.wait/pid and Open3.capture* lower (the child processes of the libuv runtime);
# the runtime of these tests has no host, so the first one run is a NotImplementedError (tests/bc2cpp/mrbbc_uv.rb runs them
# hosted)
def run(cmd)
  system(cmd)
end
run("true")
