#!/usr/bin/env ruby
# Build the pinned mrustc and Rust 1.90.0 standard library in build/mrustc/src.
# Rebuild when the pinned source tree changes. MRUSTC_REPO overrides the fork URL.
#   FORCE=1        rebuild the compiler and the library
#   PARLEVEL=<n>   parallel jobs (default: the number of CPUs)
#   MRUSTC_SEED=0  leave what a machine's first build makes to that build (scripts/seed-mrustc.rb, which needs QBE)
# Needs the mrustc build dependencies: a C++14 compiler, GNU make, patch, curl, pkg-config and libz (see its README).
require "etc"
require "fileutils"

$stdout.sync = true
root = File.expand_path("..", File.dirname(__FILE__))
Dir.chdir(root)
work = "#{root}/build/mrustc"
src = "#{work}/src"
# Replay the fork's fixes (including the borrow checker's scope ends) on upstream.
# Verify the complete tree including the inline metadata, the leaf inliner and the frontend patches.
url = ENV["MRUSTC_REPO"]
url = "https://github.com/take-cheeze/mrustc" if url.nil? || url.empty?
tree = "57fbb72cf5830e62fbead147788f78fbbd691ab0"
stamp = "#{work}/built-tree"
jobs = ENV["PARLEVEL"]
jobs = Etc.nprocessors.to_s if jobs.nil? || jobs.empty?

# Runs a command as the script's `set -e` does: when it fails, the script ends with its status.
def run!(*cmd, **opts)
  system(*cmd, **opts)
  status = $?
  exit(status.exitstatus || 1) unless status.success?
end

# The optional helpers (Linux): the fork server that keeps the frontend resident across
# builds, and the compiler that starts from a saved image of the bound standard library.
# They are linked from the compiler's build objects.
helpers = lambda do
  session = "#{root}/scripts/setup-mrustc-session.sh"
  if RUBY_PLATFORM.include?("linux") && File.executable?(session) && File.file?("#{src}/.obj/main.o")
    system(session) || warn("setup-mrustc: mrustc-session build skipped")
    if ENV["MRUSTC_SEED"] != "0" && File.executable?(ENV.fetch("NFCXX_QBE", "#{root}/build/qbe/qbe"))
      system("ruby", "#{root}/scripts/seed-mrustc.rb") || warn("setup-mrustc: the first build of a program will take longer")
    end
  end
end

if ENV["FORCE"] != "1" && File.file?(stamp) && File.read(stamp).strip == tree &&
   File.executable?("#{src}/bin/mrustc") && File.file?("#{src}/output-1.90.0/libstd.rlib.o")
  helpers.call
  exit 0
end
unless File.exist?("#{src}/.git")
  FileUtils.mkdir_p(work)
  FileUtils.rm_rf(src)
  run!("git", "clone", "--quiet", url, src)
end
run!("ruby", "scripts/mrustc-source.rb", src, url, tree)
FileUtils.rm_f(stamp)

# The steps of mrustc's build-1.90.0.sh: the compiler, the rustc source, then the libraries (core, alloc, std, ...).
make_env = { "RUSTC_VERSION" => "1.90.0", "MRUSTC_TARGET_VER" => "1.90", "OUTDIR_SUF" => "-1.90.0",
             "MINICARGO_DEFER_CODEGEN" => "1", "PARLEVEL" => jobs }
run!(make_env, "make", "-C", src, "-j#{jobs}")
run!(make_env, "make", "-C", src, "RUSTCSRC")
run!(make_env, "make", "-C", src, "-f", "minicargo.mk", "LIBS")
helpers.call
File.write(stamp, "#{tree}\n")
puts "setup-mrustc: #{src}/bin/mrustc and #{src}/output-1.90.0 built"
