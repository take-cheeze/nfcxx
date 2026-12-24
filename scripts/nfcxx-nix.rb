# "nfcxx nix ARGS...": builds build/nfcnix (tools/nix, docs/notes/nix.md) when it is missing or older than its sources, and
# becomes it. Loaded by ./nfcxx.
root = File.expand_path("..", __dir__)
tool = File.join(root, "build", "nfcnix")
dir = File.join(root, "tools", "nix")
built = File.file?(tool) && File.mtime(tool)
stale = !built || [*Dir[File.join(dir, "*.{cpp,hpp,ninja}")], *Dir[File.join(__dir__, "setup-{sqlite,zstd}.rb")]].any? { |f| File.mtime(f) > built }
if stale
  warn "nfcxx nix: building build/nfcnix (once)"
  ok = system("ninja", "-C", dir, out: File::NULL)
  unless ok
    # a failed run again, for its messages
    system("ninja", "-C", dir, out: :err) unless ok.nil?
    abort "nfcxx nix: cannot build tools/nix: it needs ninja, a C++20 compiler, curl, unzip, a network for the pinned SQLite " \
          "and zstd, and the development files of OpenSSL and liblzma (Debian and Ubuntu: apt install ninja-build g++ curl unzip libssl-dev " \
          "liblzma-dev)"
  end
end
exec(tool, *ARGV.drop(1))
