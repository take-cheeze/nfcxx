#!/usr/bin/env ruby
# Build the pinned mrustc and Rust 1.90.0 standard library in build/mrustc/src.
# Rebuild when the pinned source tree changes. MRUSTC_REPO overrides the fork URL.
#   FORCE=1        rebuild the compiler and the library
#   PARLEVEL=<n>   parallel jobs (default: the number of CPUs)
# Needs the mrustc build dependencies: a C++14 compiler, GNU make, patch, curl, pkg-config and libz (see its README).
require "etc"
require "fileutils"

$stdout.sync = true
root = File.expand_path("..", File.dirname(__FILE__))
Dir.chdir(root)
work = "#{root}/build/mrustc"
src = "#{work}/src"
# Replay the fork's fixes (including the borrow checker's scope ends) on upstream.
# Verify the complete tree including the inline metadata and leaf inliner.
url = ENV["MRUSTC_REPO"]
url = "https://github.com/take-cheeze/mrustc" if url.nil? || url.empty?
tree = "3950e88424d246b9dd5d2050e842d85410398416"
stamp = "#{work}/built-tree"
jobs = ENV["PARLEVEL"]
jobs = Etc.nprocessors.to_s if jobs.nil? || jobs.empty?

# Runs a command as the script's `set -e` does: when it fails, the script ends with its status.
def run!(*cmd, **opts)
  system(*cmd, **opts)
  status = $?
  exit(status.exitstatus || 1) unless status.success?
end

if ENV["FORCE"] != "1" && File.file?(stamp) && File.read(stamp).strip == tree &&
   File.executable?("#{src}/bin/mrustc") && File.file?("#{src}/output-1.90.0/libstd.rlib.o")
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
# The optional fork server (Linux): keeps the frontend resident across builds.
session = "\#{root}/scripts/setup-mrustc-session.sh"
if RUBY_PLATFORM.include?("linux") && File.executable?(session)
  system(session) || warn("setup-mrustc: mrustc-session build skipped")
end
File.write(stamp, "#{tree}\n")
puts "setup-mrustc: #{src}/bin/mrustc and #{src}/output-1.90.0 built"
