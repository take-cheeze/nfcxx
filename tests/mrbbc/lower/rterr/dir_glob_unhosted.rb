# Dir and FileUtils need the host (the libuv runtime; tests/bc2cpp/mrbbc_uv.rb runs them hosted): without it the
# constant is a NotImplementedError
Dir.glob("*.rb")
