# "nfcxx cmake ARGS..." and "nfcxx ctest ARGS...": builds build/nfcmake (tools/cmake and lib/ast/cmake, docs/notes/nfcast-cmake.md) when it is missing or
# older than its sources, and becomes it. Loaded by ./nfcxx.
root = File.expand_path("..", __dir__)
tool = File.join(root, "build", "nfcmake")
dir = File.join(root, "tools", "cmake")
stale = lambda do
  built = File.file?(tool) && File.exist?(File.join(root, "build", "nfctest")) && File.mtime(tool)
  !built || [*Dir[File.join(dir, "*.{cpp,hpp,ninja}")], *Dir[File.join(root, "lib/ast/cmake/*.{cpp,hpp}")],
             *Dir[File.join(root, "lib/poly/nfcpoly.{cpp,hpp}")]].any? { |f| File.mtime(f) > built }
end
if stale.call
  # one at a time: the others find it built
  require "fileutils"
  FileUtils.mkdir_p(File.dirname(tool))
  lock = File.open("#{tool}.lock", File::RDWR | File::CREAT, 0o644)
  lock.flock(File::LOCK_EX)
end
if stale.call
  warn "nfcxx cmake: building build/nfcmake (once)"
  ok = system("ninja", "-C", dir, out: File::NULL)
  unless ok
    # a failed run again, for its messages
    system("ninja", "-C", dir, out: :err) unless ok.nil?
    abort "nfcxx cmake: cannot build tools/cmake: it needs ninja and a C++17 compiler"
  end
end
lock&.close
exec(ARGV[0] == "ctest" ? File.join(root, "build", "nfctest") : tool, *ARGV.drop(1))
