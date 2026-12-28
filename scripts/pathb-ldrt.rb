#!/usr/bin/env ruby
# Path B long double support library (be/nfcxx_ldrt.c, docs/notes/pathb-longdouble.md). Prints the path of libnfcxxld.a,
# building it with the host C compiler first when it is missing or older than its source. Every Path B link step adds
# the archive after its objects: $(scripts/pathb-ldrt.rb) (the archive only pulls in the helpers a program calls).
# PATHB_LDRT_OUT: build somewhere else (default build/pathb-ldrt). In a tree that cannot be written, build/pathb-ldrt's archives are
# used when they are there, and what is missing goes to a directory of the user's (scripts/state-dir.rb).
# NFCXX_LDRT_X86=1: the x86-64 variant of the checked float-to-integer conversions (saturating, as gcc on x86-64, instead of
# the abort), built into build/pathb-ldrt-x86 unless PATHB_LDRT_OUT is set. Only the stage-2 front end links it
# (scripts/selfhost-cpfe.sh); user programs keep the trap.
# --target=mingw64: the archive for programs of Path B's Windows target (scripts/pathb-cc.rb --target=mingw64,
# docs/notes/pathb-windows.md), built into build/pathb-ldrt-mingw64 by MinGW-w64's gcc from the same source and the sources of
# EDG's helpers (EDG_HELPERS below; PATHB_EDG_SRC as in scripts/setup-pathb.sh).
require "fileutils"
require "open3"
require_relative "state-dir"

# A variable that is unset or empty is nil (bash's ${VAR:-default}).
def env(name)
  v = ENV[name]
  v.nil? || v.empty? ? nil : v
end

# Runs a command; a failure ends the script with its status (bash's set -e).
def run!(*cmd, **opts)
  return if system(*cmd, **opts)
  exit($?.exitstatus || 1)
end

# The Windows archive: one member per source, for GNU ld to take only what a program calls. The C++ ones are EDG's: c99_complex
# (complex arithmetic) and error (the abort message it prints).
MINGW_CXX_MEMBERS = %w[c99_complex error].freeze
def mingw64_archive(root, out)
  lib = "#{out}/libnfcxxld.a"
  edg = env("PATHB_EDG_SRC") || "#{root}/3rd/edg"
  srcs = ["#{root}/be/nfcxx_ldrt.c", "#{root}/be/nfcxx_vla.c", "#{root}/be/nfcxx_ompnest.c", "#{root}/be/nfcxx_c99_complex.c", __FILE__] + MINGW_CXX_MEMBERS.map { |m| "#{edg}/lib_src/#{m}.c" }
  srcs.each { |f| abort "pathb-ldrt: no #{f}" unless File.file?(f) }
  return lib if File.file?(lib) && File.mtime(lib) >= srcs.map { |f| File.mtime(f) }.max

  FileUtils.mkdir_p(out)
  tmp, st = Open3.capture2("mktemp", "-d", "#{out}/.tmp.XXXXXX")
  exit(st.exitstatus || 1) unless st.success?
  tmp = tmp.sub(/\n+\z/, "")
  at_exit { FileUtils.rm_rf(tmp) }
  gcc = env("NFCXX_CC") || "x86_64-w64-mingw32-gcc"
  gxx = env("NFCXX_CXX") || "x86_64-w64-mingw32-g++"
  run!(gcc, "-O2", "-fno-strict-aliasing", "-c", "-o", "#{tmp}/nfcxx_ldrt.o", "#{root}/be/nfcxx_ldrt.c")
  run!(gcc, "-O2", "-fno-strict-aliasing", "-c", "-o", "#{tmp}/nfcxx_vla.o", "#{root}/be/nfcxx_vla.c")
  run!(gcc, "-O2", "-fno-strict-aliasing", "-c", "-o", "#{tmp}/nfcxx_ompnest.o", "#{root}/be/nfcxx_ompnest.c")
  # EDG's runtime.h names ::new_handler, which EDG's own <new> declares; the macros are those of EDG's configuration
  File.write("#{tmp}/pre.h", "#include <new>\nusing std::new_handler;\n")
  defs = %w[LOWER_VARIABLE_LENGTH_ARRAYS FLOAT80_ENABLING_POSSIBLE FLOAT128_ENABLING_POSSIBLE].map { |d| "-D__EDG_#{d}=1" }
  # complex arithmetic with gcc's results, in place of c99_complex's functions of the same names (scripts/edg-complex.sh)
  run!(gcc, "-O2", "-ffp-contract=off", "-c", "-o", "#{tmp}/nfcxx_complex.o", "#{root}/be/nfcxx_c99_complex.c")
  defs += Open3.capture2("x86_64-w64-mingw32-nm", "-g", "--defined-only", "#{tmp}/nfcxx_complex.o")[0].lines.filter_map do |l|
    name = l.split[2]
    "-D#{name}=__edg#{name}" if name && name.start_with?("__c99_")
  end
  MINGW_CXX_MEMBERS.each do |m|
    run!(gxx, "-x", "c++", "-std=gnu++17", "-O2", "-w", "-include", "#{tmp}/pre.h", *defs, "-I#{edg}/lib_src", "-I#{edg}/src",
         "-c", "-o", "#{tmp}/#{m}.o", "#{edg}/lib_src/#{m}.c")
  end
  run!("x86_64-w64-mingw32-ar", "rcs", "#{tmp}/libnfcxxld.a", "#{tmp}/nfcxx_ldrt.o", "#{tmp}/nfcxx_vla.o", "#{tmp}/nfcxx_ompnest.o", "#{tmp}/nfcxx_complex.o", *MINGW_CXX_MEMBERS.map { |m| "#{tmp}/#{m}.o" })
  File.rename("#{tmp}/libnfcxxld.a", lib)
  lib
end

# The archive NAME that is there and not older than SOURCES: OUT's, or the tree's when OUT is a directory of the user's in its
# place (scripts/state-dir.rb); nil when it must be built
def built_archive(root, out, name, sources)
  dirs = [out]
  dirs << "#{root}/build/#{File.basename(out)}" unless env("PATHB_LDRT_OUT")
  newest = sources.select { |f| File.exist?(f) }.map { |f| File.mtime(f) }.max
  dirs.map { |d| "#{d}/#{name}" }.find { |f| File.file?(f) && (newest.nil? || File.mtime(f) >= newest) }
end

root = File.expand_path("..", File.expand_path(File.dirname(__FILE__)))   # (__FILE__ is $0 here; a compiled build has its source's)
out = env("PATHB_LDRT_OUT") || StateDir.for(root, "pathb-ldrt")
defines = []
if ENV["NFCXX_LDRT_X86"] == "1"
  out = env("PATHB_LDRT_OUT") || StateDir.for(root, "pathb-ldrt-x86")
  defines = ["-DNFCXX_FLOAT_TO_INT_X86"]
end
if ARGV.include?("--target=mingw64")
  puts mingw64_archive(root, env("PATHB_LDRT_OUT") || StateDir.for(root, "pathb-ldrt-mingw64"))
  exit
end
# NFCXX_GCC names cosmocc with --cosmo: the archive is cosmo's own (build/pathb-ldrt-cosmo), built by that compiler.
cc_bin = env("NFCXX_GCC") || "cc"
out = env("PATHB_LDRT_OUT") || StateDir.for(root, "pathb-ldrt-cosmo") if cc_bin.include?("cosmocc")
src = "#{root}/be/nfcxx_ldrt.c"
vla = "#{root}/be/nfcxx_vla.c" # variable-length arrays: ahead of EDG's allocator, whose one pool threads would share
nest = "#{root}/be/nfcxx_ompnest.c" # num_threads(A, B, C): a member of its own, which needs libgomp
lib = built_archive(root, out, "libnfcxxld.a", [src, vla, nest])
if lib.nil?
  lib = "#{out}/libnfcxxld.a"
  FileUtils.mkdir_p(out)
  tmp, st = Open3.capture2("mktemp", "-d", "#{out}/.tmp.XXXXXX")
  exit(st.exitstatus || 1) unless st.success?
  tmp = tmp.sub(/\n+\z/, "")
  at_exit { FileUtils.rm_rf(tmp) }
  # -ffunction-sections: one helper per archive member would be better, but one object for them keeps the link line trivial
  run!(cc_bin, "-O2", "-fno-strict-aliasing", "-fPIC", *defines, "-c", "-o", "#{tmp}/nfcxx_ldrt.o", src)
  run!(cc_bin, "-O2", "-fno-strict-aliasing", "-fPIC", "-c", "-o", "#{tmp}/nfcxx_vla.o", vla)
  run!(cc_bin, "-O2", "-fno-strict-aliasing", "-fPIC", "-c", "-o", "#{tmp}/nfcxx_ompnest.o", nest)
  run!("ar", "rcs", "#{tmp}/libnfcxxld.a", "#{tmp}/nfcxx_ldrt.o", "#{tmp}/nfcxx_vla.o", "#{tmp}/nfcxx_ompnest.o")
  File.rename("#{tmp}/libnfcxxld.a", lib)
end

# A Path B harness with zero-cost exception handling (scripts/setup-pathb.sh writes eh-tables next to its cpfe) links the
# Itanium C++ ABI runtime of libstdc++ (docs/notes/pathb-zero-cost-eh.md). Every Path B link names EDG's libC.a after this
# archive and ahead of libstdc++ (the frames mode's order: libC.a's EH runtime must win there); in this mode libstdc++ must
# provide the C++ ABI, its EH runtime, RTTI and operator new instead. So the script prints a GNU ld input script in place of
# the archive (as glibc's libc.so is one): INPUT puts the archive, the lowering's helpers, libstdc++ and libgcc_s at this
# position of the link line. The helpers (C99 complex arithmetic, and the abort message it prints) are
# libC.a's own members, copied into libnfcxxedg.a with their symbols weak: libC.a after the script then gives nothing, and a link that does not
# name it (g++ x.o $(scripts/pathb-ldrt.rb)) has everything. Not for cosmo (its own C++ runtime) or macOS (ld64 reads no
# linker scripts).
# After libstdc++ the script names libnfcxxedgrt.a, a copy of libC.a whose type_info objects, vtables and type names
# (_ZTI*, _ZTV*, _ZTS*) are local symbols. Only an object of the gcc backend in the program (the default backend's
# fallback for one file) calls into it: its throw.o, rtti.o and eh_util.o need std::type_info::operator==,
# std::bad_cast::bad_cast() and the like, which libstdc++ has inline only, so libC.a's typeinfo.o and exception.o would
# come into the link. Their definitions of the vtables of std::type_info, of __cxxabiv1's type_info classes, of
# std::exception, and the fundamental types' type_info objects are weak; an object's definition wins over libstdc++.so's,
# so every type_info of the program, the Path B objects' too, would point at EDG's vtables, which lack the slots
# libstdc++'s personality routine calls: a throw in Path B code crashes. Local in the copy, they serve EDG's runtime
# only. Everything libstdc++ exports comes from libstdc++ (it is searched first), and libC.a itself, after the script,
# then gives nothing.
EDG_HELPERS = %w[c99_complex.o nfcxx_complex.o error.o].freeze

# the harness's libC.a: EDG_LIB, else EDG_BUILD's lib, else build/edg/lib (each File.join of a value worked out first: the
# compiled script, scripts/nfcxx-mrbbc.rb, takes the File calls in this form)
def edg_libc(root)
  build = env("EDG_BUILD") || "#{root}/build/edg"
  dir = env("EDG_LIB") || File.join(build, "lib")
  File.join(dir, "libC.a")
end

# libnfcxxedg.a in out: the EDG_HELPERS members of the harness's libC.a, or nil when there is no libC.a
def edg_helpers(root, out)
  libc = edg_libc(root)
  return nil unless File.file?(libc)

  lib = "#{out}/libnfcxxedg.a"
  built = built_archive(root, out, "libnfcxxedg.a", [libc, __FILE__])
  return built if built

  members = Open3.capture2("ar", "t", libc)[0].split("\n") & EDG_HELPERS
  return nil if members.empty?

  tmp, st = Open3.capture2("mktemp", "-d", "#{out}/.edg.XXXXXX")
  exit(st.exitstatus || 1) unless st.success?
  tmp = tmp.sub(/\n+\z/, "")
  at_exit { FileUtils.rm_rf(tmp) }

  # each command runs in tmp through its chdir: (a compiled build, scripts/nfcxx-mrbbc.rb, lowers no block chdir)
  run!("ar", "x", libc, *members, chdir: tmp)
  # weak: a strong definition elsewhere in the link wins wherever it is. The definitions only: objcopy --weaken takes the undefined
  # symbols too, and a weak reference pulls nothing from libgcc.a (arm64's __multf3 of a complex long double was a call of 0)
  members.each do |m|
    defs = Open3.capture2("nm", "-g", "--defined-only", m, chdir: tmp)[0].lines.filter_map { |l| l.split[2] }
    File.write("#{tmp}/weak.txt", defs.join("\n") + "\n")
    run!("objcopy", "--weaken-symbols=#{tmp}/weak.txt", m, chdir: tmp)
  end
  run!("ar", "rcs", "libnfcxxedg.a", *members, chdir: tmp)
  File.rename("#{tmp}/libnfcxxedg.a", lib)
  lib
end

# libnfcxxedgrt.a in out: libC.a with its _ZTI/_ZTV/_ZTS definitions made local symbols, or nil when there is no libC.a
def edg_runtime(root, out)
  libc = edg_libc(root)
  return nil unless File.file?(libc)

  lib = "#{out}/libnfcxxedgrt.a"
  built = built_archive(root, out, "libnfcxxedgrt.a", [libc, __FILE__])
  return built if built

  syms = Open3.capture2("nm", "--defined-only", libc, err: File::NULL)[0].lines.filter_map do |l|
    f = l.split
    f[2] if f.size == 3 && f[2].match?(/\A_ZT[IVS]/)
  end.uniq
  tmp, st = Open3.capture2("mktemp", "-d", "#{out}/.edgrt.XXXXXX")
  exit(st.exitstatus || 1) unless st.success?
  tmp = tmp.sub(/\n+\z/, "")
  at_exit { FileUtils.rm_rf(tmp) }
  File.write("#{tmp}/local.txt", syms.join("\n") + "\n")
  run!("objcopy", "--localize-symbols=#{tmp}/local.txt", libc, "#{tmp}/libnfcxxedgrt.a")
  File.rename("#{tmp}/libnfcxxedgrt.a", lib)
  lib
end

# A Mach-O host (macOS) has no linker scripts (ld64 reads none), so the same helpers come as one archive instead: the long
# double archive's member and the EDG_HELPERS members of libC.a, with libC.a itself out of the link. The links name
# libc++ (the host C++ library, with its C++ ABI and EH runtime) in its place.
def mach_eh_archive(root, out, ldrt_lib)
  libc = edg_libc(root)
  abort "pathb-ldrt: no #{libc} for the helpers #{EDG_HELPERS.join(' ')}" unless File.file?(libc)

  lib = "#{out}/libnfcxxld-eh.a"
  return lib if File.file?(lib) && File.mtime(lib) >= [File.mtime(ldrt_lib), File.mtime(libc)].max

  members = Open3.capture2("ar", "t", libc)[0].split("\n") & EDG_HELPERS
  abort "pathb-ldrt: #{libc} lacks some of #{EDG_HELPERS.join(' ')}" unless members.size == EDG_HELPERS.size

  tmp, st = Open3.capture2("mktemp", "-d", "#{out}/.mach.XXXXXX")
  exit(st.exitstatus || 1) unless st.success?
  tmp = tmp.sub(/\n+\z/, "")
  at_exit { FileUtils.rm_rf(tmp) }
  run!("ar", "x", ldrt_lib, chdir: tmp)
  run!("ar", "x", libc, *members, chdir: tmp)
  objs = Dir.glob(File.join(tmp, "*.o")).map { |f| File.basename(f) }
  run!("ar", "rcs", "libnfcxxld-eh.a", *objs, chdir: tmp)
  File.rename("#{tmp}/libnfcxxld-eh.a", lib)
  lib
end

# A -static link: GCC ships no libgcc_s.a (the unwinder is libgcc_eh.a there), and the links name -lgcc_s, the script below
# too. The driver adds -L of this directory to a -static link (scripts/nfcxx-pathb.rb), where the name is a script for gcc_eh.
static_stub = "#{out}/static/libgcc_s.a"
unless File.file?(static_stub)
  FileUtils.mkdir_p("#{out}/static")
  File.write("#{static_stub}.#{Process.pid}", "INPUT ( -lgcc_eh )\n")
  File.rename("#{static_stub}.#{Process.pid}", static_stub)
end
# -static-libstdc++: the same for -lstdc++, in a directory of its own (libgcc_s stays shared unless -static-libgcc asks too)
static_cxx = "#{out}/static-cxx/libstdc++.a"
# (a directory of the user's serves each compiler that runs from there: the script is made again for each link)
unless File.file?(static_cxx) && out.start_with?("#{root}/")
  system_cxx = Open3.capture2(cc_bin, "-print-file-name=libstdc++.a")[0].chomp
  if system_cxx.start_with?("/") # the bare name: this compiler has none
    FileUtils.mkdir_p("#{out}/static-cxx")
    File.write("#{static_cxx}.#{Process.pid}", "INPUT ( #{system_cxx} )\n")
    File.rename("#{static_cxx}.#{Process.pid}", static_cxx)
  end
end

cpfe = env("PATHB_CPFE") || "#{root}/build/pathb/cmake/bin/cpfe"
darwin = Open3.capture2("uname", "-s")[0].chomp == "Darwin"
if File.file?(File.join(File.dirname(cpfe), "eh-tables")) && !cc_bin.include?("cosmocc") && darwin
  lib = mach_eh_archive(root, out, lib)
elsif File.file?(File.join(File.dirname(cpfe), "eh-tables")) && !cc_bin.include?("cosmocc")
  # named .a: the drivers pass a .a to the link as it is (GNU ld reads a link script whatever its name)
  script = "#{out}/libnfcxxld-eh.a"
  helpers = edg_helpers(root, out)
  edgrt = edg_runtime(root, out)
  # AS_NEEDED: a C library that uses neither does not get to depend on them where the linker's --as-needed is off (nixpkgs).
  # Again after libnfcxxedgrt.a, whose members may be the first to use them.
  cxx = "AS_NEEDED ( -lstdc++ -lgcc_s )"
  text = "/* nfcxx: scripts/pathb-ldrt.rb, a Path B link with exception tables (docs/notes/pathb-zero-cost-eh.md) */\n" \
         "INPUT ( #{lib}#{helpers ? " #{helpers}" : ""} #{cxx}#{edgrt ? " #{edgrt} #{cxx}" : ""} )\n"
  unless File.file?(script) && File.read(script) == text
    File.write("#{script}.#{Process.pid}", text)
    File.rename("#{script}.#{Process.pid}", script)
  end
  lib = script
end
puts lib
