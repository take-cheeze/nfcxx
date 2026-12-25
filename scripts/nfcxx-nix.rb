# "nfcxx nix ARGS...": builds build/nfcnix (tools/nix and lib/ast/nix, docs/notes/nix.md) when it is missing or older than its sources, and
# becomes it; "nfcxx nix-shell ARGS..." is "nfcxx nix nix-shell ARGS...", and so are the other old commands. Loaded by ./nfcxx.
root = File.expand_path("..", __dir__)
tool = File.join(root, "build", "nfcnix")
dir = File.join(root, "tools", "nix")
stale = lambda do
  built = File.file?(tool) && File.mtime(tool)
  !built || [*Dir[File.join(dir, "*.{cpp,hpp,ninja}")], *Dir[File.join(root, "lib/ast/nix/*.{cpp,hpp}")],
             *Dir[File.join(__dir__, "setup-{sqlite,zstd,curl}.rb")]].any? { |f| File.mtime(f) > built }
end
if stale.call
  # one at a time: the others find it built
  require "fileutils"
  FileUtils.mkdir_p(File.dirname(tool))
  lock = File.open("#{tool}.lock", File::RDWR | File::CREAT, 0o644)
  lock.flock(File::LOCK_EX)
end
if stale.call
  warn "nfcxx nix: building build/nfcnix (once)"
  ok = system("ninja", "-C", dir, out: File::NULL)
  unless ok
    # a failed run again, for its messages
    system("ninja", "-C", dir, out: :err) unless ok.nil?
    abort "nfcxx nix: cannot build tools/nix: it needs ninja, CMake, a C++20 compiler, curl, unzip, a network for the pinned SQLite, zstd, " \
          "AWS-LC, nghttp2 and curl, and the development files of liblzma (Debian and Ubuntu: apt install ninja-build cmake g++ curl unzip " \
          "liblzma-dev)"
  end
end
lock&.close
exec(tool, *(ARGV[0] == "nix" ? ARGV.drop(1) : ARGV))
