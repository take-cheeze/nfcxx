# The driver's compiled helpers (scripts/nfcxx-mrbbc.rb): the launchers' freshness check (scripts/nfcxx-mrbbc-fresh.sh) agrees
# with the driver's, a helper goes stale when a compiler input changes (its stamp), the check is cheap, and with each helper
# built, the driver's three hooks give the same answers through the executable as through the in-process Ruby.
#   ruby tests/driver-mrbbc/run.rb        (NFCXX_DRIVER_MRBBC_REQUIRE=1: a helper that is not built fails, else it is skipped)
root = File.expand_path("../..", __dir__)
require File.join(root, "scripts/nfcxx-body")
require File.join(root, "scripts/nfcxx-setup")
require File.join(root, "scripts/pathb-cg")
require "fileutils"
require "open3"
require "tmpdir"

$pass = 0
$fail = 0
def expect(label, ok, detail = nil)
  if ok then $pass += 1 else $fail += 1; puts "FAIL #{label}#{detail ? ": #{detail}" : ""}" end
end

# 1. the launchers apply the driver's freshness rule: each sources scripts/nfcxx-mrbbc-fresh.sh and asks it about its own
# executable, and that bash check agrees with NfcxxMrbbc.stamp_fresh? on every case below
NfcxxMrbbc::HELPERS.each_value do |helper|
  expect("#{helper.name}: script #{helper.script} exists", File.file?(File.join(root, "scripts", helper.script))) if helper.script
  (helper.build + helper.stale).each { |path| expect("#{helper.name}: #{path} exists", File.file?(File.join(root, path))) }
end
NfcxxMrbbc::HELPERS.each_key do |name|
  launcher = File.join(root, "scripts", name)
  next unless File.file?(launcher)   # helpers the driver runs in place of a planner script have no launcher
  # nor has a helper built from that very script (scripts/pathb-ssa-build, which scripts/pathb-cc.rb runs in its place)
  next if NfcxxMrbbc::HELPERS[name].script == name
  text = File.read(launcher)
  expect("#{name}: launcher executable", text.include?("exe=$root/build/mrbbc-scripts/#{name}\n"))
  expect("#{name}: launcher uses the shared check",
         text.include?(%(. "$root/scripts/nfcxx-mrbbc-fresh.sh"\n)) && text.include?(%(nfcxx_mrbbc_fresh "$root" "$exe" && fresh=1\n)) &&
         !text.include?("for source in"))
end

FRESH_SH = File.join(root, "scripts/nfcxx-mrbbc-fresh.sh")
def bash_fresh?(tree, exe)
  _, _, st = Open3.capture3("bash", "-c", '. "$1"; nfcxx_mrbbc_fresh "$2" "$3"', "-", FRESH_SH, tree, exe)
  st.success?
end
# both checks give WANT for EXE in TREE
def agree(label, tree, exe, want)
  ruby = NfcxxMrbbc.stamp_fresh?(exe, tree)
  bash = bash_fresh?(tree, exe)
  expect("freshness: #{label}", ruby == want && bash == want, "want #{want}, Ruby #{ruby}, bash #{bash}")
end

Dir.mktmpdir("driver-mrbbc") do |tree|
  t0 = Time.at(1_600_000_000)
  outside = File.join(tree, "outside-tool")          # an input given by absolute path (an overridden code generator)
  inputs = %w[scripts/a.rb bc2cpp/tools/bc2cpp/b.rb build/pathb-cg/pathb-cg] + [outside]
  inputs.each do |path|
    full = path.start_with?("/") ? path : File.join(tree, path)
    FileUtils.mkdir_p(File.dirname(full))
    File.write(full, path)
    File.utime(t0, t0, full)
  end
  exe = File.join(tree, "build/mrbbc-scripts/helper")
  FileUtils.mkdir_p(File.dirname(exe))
  File.write(exe, "#!/bin/sh\n")
  File.chmod(0o755, exe)
  File.utime(t0 + 10, t0 + 10, exe)
  agree("no stamp", tree, exe, false)
  NfcxxMrbbc.write_stamp(exe, ["test"], inputs, tree)
  agree("built after every input", tree, exe, true)
  expect("stamp lists the inputs", NfcxxMrbbc.stamp_inputs(exe) == inputs)
  Dir.mktmpdir("driver-mrbbc-copy") do |dir|   # an installed copy: the executable has the paths of the tree it was built in
    copy = File.join(dir, "copy")
    FileUtils.cp_r(tree, copy, preserve: true)
    agree("in a copy of the tree", copy, File.join(copy, "build/mrbbc-scripts/helper"), false)
    link = File.join(dir, "link")
    File.symlink(tree, link)
    agree("through a link to the tree", link, File.join(link, "build/mrbbc-scripts/helper"), true)
  end
  [["a newer source", "scripts/a.rb", 20], ["a newer compiler file", "bc2cpp/tools/bc2cpp/b.rb", 20],
   ["a newer code generator", "build/pathb-cg/pathb-cg", 20], ["a newer input outside the tree", outside, 20],
   ["an input newer by a fraction of a second", "scripts/a.rb", 10.25], ["an input as old as the executable", "scripts/a.rb", 10]].each do |label, path, at|
    full = path.start_with?("/") ? path : File.join(tree, path)
    File.utime(t0 + at, t0 + at, full)
    agree(label, tree, exe, at <= 10)
    File.utime(t0, t0, full)
  end
  File.rename(File.join(tree, "scripts/a.rb"), File.join(tree, "a.rb"))
  agree("a missing input", tree, exe, false)
  File.rename(File.join(tree, "a.rb"), File.join(tree, "scripts/a.rb"))
  agree("the input back", tree, exe, true)
  stamp = NfcxxMrbbc.stamp_path(exe)
  good = File.read(stamp)
  { "another stamp version" => good.sub("stamp 1", "stamp 2"), "no digest line" => good.sub(/^digest .*\n/, ""),
    "an empty stamp" => "" }.each do |label, text|
    File.write(stamp, text)
    agree(label, tree, exe, false)
  end
  File.write(stamp, good)
  File.chmod(0o644, exe)
  agree("an executable that is not executable", tree, exe, false)
  File.chmod(0o755, exe)
  # the stamp's digest: unchanged inputs are up to date (and their executable fresh again); a changed byte or setting is not
  File.utime(t0 + 20, t0 + 20, File.join(tree, "bc2cpp/tools/bc2cpp/b.rb"))
  expect("up_to_date! with the same bytes", NfcxxMrbbc.up_to_date!(exe, ["test"], tree) && NfcxxMrbbc.stamp_fresh?(exe, tree))
  expect("up_to_date! with other settings", !NfcxxMrbbc.up_to_date!(exe, ["other"], tree))
  File.write(File.join(tree, "build/pathb-cg/pathb-cg"), "another one")
  expect("up_to_date! with another code generator", !NfcxxMrbbc.up_to_date!(exe, ["test"], tree))
end

# 1b. the real stamps: each built helper's stamp lists its sources and the compiler's inputs, and in a copy of those inputs
# (times kept) the helper is fresh, touching a bc2cpp tool source or the code generator makes it stale, and touching a file the
# build does not read (another bc2cpp file) does not. The check's cost on the driver's hot path is measured.
NfcxxMrbbc::HELPERS.each_key do |name|
  exe = NfcxxMrbbc.exe_path(name)
  inputs = NfcxxMrbbc.stamp_inputs(exe)
  next unless inputs && NfcxxMrbbc.fresh?(name)
  codegen = NfcxxMrbbc.stamp_name(ENV.fetch("QBE", File.join(root, "tools/pathb-cg/main.cpp")))
  missing = NfcxxMrbbc.sources(name) + %w[scripts/nfcxx-mrbbc.rb scripts/setup-mrbbc-scripts.rb bc2cpp/tools/bc2cpp/bc2cpp.rb
                                           bc2cpp/tools/script_world/mrbbc_build.rb scripts/pathb-qbe-emit.rb
                                           tests/mrbbc/runtime/mrbrt.c build/mrbbc/mrbbc_lower tools/mrbbc/mrb_lower.cpp
                                           Gemfile.lock scripts/mrbbc-codegen] + [codegen] - inputs
  expect("#{name}: stamp lists the build's inputs", missing.empty?, "missing #{missing.inspect}")
  tool = inputs.find { |path| path.start_with?("bc2cpp/tools/bc2cpp/") && path != "bc2cpp/tools/bc2cpp/bc2cpp.rb" }
  unread = Dir.glob("bc2cpp/tools/bc2cpp/*.rb", base: root).sort.find { |path| !inputs.include?(path) }
  Dir.mktmpdir("driver-mrbbc-#{name}") do |tree|
    copy = lambda do |path|
      next if path.start_with?("/")
      dest = File.join(tree, path)
      FileUtils.mkdir_p(File.dirname(dest))
      FileUtils.cp(File.join(root, path), dest, preserve: true)
    end
    (inputs + [unread]).each(&copy)
    copied_codegen = codegen.start_with?("/") ? nil : File.join(tree, codegen)
    texe = File.join(tree, "build/mrbbc-scripts", name)
    FileUtils.mkdir_p(File.dirname(texe))
    FileUtils.cp(exe, texe, preserve: true)
    # (the stamp of a build in TREE)
    File.write(NfcxxMrbbc.stamp_path(texe), File.read(NfcxxMrbbc.stamp_path(exe)).sub(/ root=.*/) { " root=#{tree}" })
    agree("#{name}: untouched", tree, texe, true)
    later = File.mtime(texe) + 1
    [["a bc2cpp tool source (#{tool})", File.join(tree, tool), false], ["the code generator", copied_codegen, false],
     ["a bc2cpp file the build did not read (#{unread})", unread && File.join(tree, unread), true]].each do |label, path, want|
      next unless path
      old = File.mtime(path)
      File.utime(later, later, path)
      agree("#{name}: touching #{label}", tree, texe, want)
      File.utime(old, old, path)
    end
    agree("#{name}: untouched again", tree, texe, true)
  end
  # (the fastest of 20 batches: the other suites of a CI run, which share the processors, only add to a batch's time)
  n = 100
  us = Array.new(20) do
    start = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    n.times { NfcxxMrbbc.fresh?(name) }
    (Process.clock_gettime(Process::CLOCK_MONOTONIC) - start) * 1e6 / n
  end.min
  puts format("fresh?(%s): %.1f us (%d inputs)", name, us, inputs.size)
  # The cost is one File.mtime per input: a couple of microseconds each here, five on a CI runner. The bound is per input, so
  # that it grows with the stamp and leaves room for a runner that is slow for a second (a fixed 1 ms failed there with about
  # 115 inputs at 570 us, when one helper's batches all ran at half speed).
  bound = 20 * inputs.size
  expect("#{name}: fresh? costs under 20 us an input", us < bound, format("%.1f us for %d inputs", us, inputs.size))
end

# 2. the hooks, compiled against Ruby
def both(name, env_holder)
  %w[mrbbc ruby].map do |mode|
    var = NfcxxMrbbc::HELPERS.fetch(name).var
    old = ENV[var]
    ENV[var] = mode
    env_holder&.instance_variable_set(:@env, { var => mode })
    begin
      yield
    ensure
      old ? ENV[var] = old : ENV.delete(var)
    end
  end
end

require_all = ENV["NFCXX_DRIVER_MRBBC_REQUIRE"] == "1"
NfcxxMrbbc::HELPERS.each_key do |name|
  next if NfcxxMrbbc.fresh?(name)
  if require_all then expect("#{name}: built and fresh", false, "run scripts/setup-mrbbc-scripts.sh")
  else puts "skip #{name}: not built or stale (scripts/setup-mrbbc-scripts.sh)" end
end

if NfcxxMrbbc.fresh?("nfcxx-sanitize")
  ["", "undefined", "bounds,", ",bounds", "bounds,,null", "undefined,foo", "address", "null,", "thread"].product(%w[0 1]).each do |s, fs|
    a, b = both("nfcxx-sanitize", nil) { NfcxxSetup.sanitize_message(s, fs) }
    expect("sanitize #{s.inspect} #{fs}", a == b, "#{a.inspect} vs #{b.inspect}")
  end
end

if NfcxxMrbbc.fresh?("nfcxx-emit-hip")
  [[], ["-I", "-Iinc", "", "-O2", "-D", "-DX=1 2", "-Ufoo", "plan", "x\ny", "-L/x", "-include", "-iquote"]].each do |cflags|
    a, b = both("nfcxx-emit-hip", NfcxxBody) { NfcxxBody.hip_options(cflags) }
    expect("emit-hip #{cflags.size} words", a == b, "#{a.inspect} vs #{b.inspect}")
  end
end

if NfcxxMrbbc.fresh?("nfcxx-state-records")
  [[], [["only", []]], [["root", ["/r/x y"]], ["tmp", [""]], ["inputs", %w[a.cu b.cu]], ["", [""]], ["tmp", ["a\nb", "$HOME=1"]]]].each do |groups|
    a, b = both("nfcxx-state-records", NfcxxBody) { NfcxxBody.state_records(groups).b }
    expect("state records #{groups.size} groups", a == b, "#{a.inspect} vs #{b.inspect}")
  end
end

# pathb-ir-flat: the same passes through the executable and through CRuby on pathb-ir-opt.rb give the same IR, or status 3
if NfcxxMrbbc.fresh?("pathb-ir-flat")
  require "open3"
  require "rbconfig"
  exe = NfcxxMrbbc.exe_path("pathb-ir-flat")
  args = %w[--prune-unused --strip-leaf-eh --inline --hoist-pure --scope-facts --max-caller=30000 --shrink-eh-frames]
  taken = 0
  Dir[File.join(root, "tests/pathb-ir-opt/**/*.ir")].sort.each do |ir|
    got = NfcxxMrbbc.run(exe, [*args, ir])
    next if got && got[2] == 3

    taken += 1
    out, _err, st = Open3.capture3(RbConfig.ruby, File.join(root, "scripts/pathb-ir-opt.rb"), *args, ir, binmode: true)
    expect("pathb-ir-flat #{File.basename(ir)}", got && got[0] == out && got[2] == st.exitstatus,
           got ? "status #{got[2]} vs #{st.exitstatus}, #{got[0].bytesize} vs #{out.bytesize} bytes" : "not started")
  end
  expect("pathb-ir-flat takes most files", taken > 20, "#{taken}")
end

# pathb-ir-opt: scripts/pathb-cc.rb's passes (the default inline,hoist-pure set) through the executable and through CRuby give
# the same IR and status on every IR of tests/pathb-ir-opt
if NfcxxMrbbc.fresh?("pathb-ir-opt")
  require "open3"
  require "rbconfig"
  exe = NfcxxMrbbc.exe_path("pathb-ir-opt")
  passes = %w[--prune-unused --strip-leaf-eh --inline --hoist-pure --scope-facts --max-caller=30000 --shrink-eh-frames]
  Dir[File.join(root, "tests/pathb-ir-opt/**/*.ir")].sort.each do |ir|
    [passes, %w[--inline --sroa]].each do |args|
      out, _err, st = Open3.capture3(RbConfig.ruby, File.join(root, "scripts/pathb-ir-opt.rb"), *args, ir, binmode: true)
      got = NfcxxMrbbc.run(exe, [*args, ir])
      expect("pathb-ir-opt #{args.size} passes #{File.basename(ir)}", got && got[0] == out && got[2] == st.exitstatus,
             got ? "status #{got[2]} vs #{st.exitstatus}, #{got[0].bytesize} vs #{out.bytesize} bytes" : "not started")
    end
  end
end

# 3. the helpers that replace a script the driver runs as a process of its own (the planners, the runner, the Path B compile and
# its front-end stage, the gcc backend's C compiler, the link's runtime archives): the executable and CRuby on the script give
# the same output, messages, status and files, each in a fresh copy of the same working directory
require "rbconfig"
SAMPLES = {
  "hello.c" => "#include <stdio.h>\nint main(void) { puts(\"hi\"); return 0; }\n",
  "hello.cpp" => "#include <cstdio>\nstruct S { ~S() { std::puts(\"bye\"); } };\nint main() { S s; return 0; }\n",
  "bad.cpp" => "int main() { return undeclared; }\n",
  # GNU vector operations: the front end lists vector helpers, which pathb-cc compiles and joins to the object
  "vec.cpp" => File.read(File.join(root, "tests/cases/vector_ops.cpp")),
  # gcc-cc's filters: the unroll pragma it drops, and a COMDAT function it compiles without __weak__
  "edg.c" => "#pragma GCC unroll 4\nint __attribute__((__weak__)) /* COMDAT group: f */ f(int x) { return x + 1; }\n" \
             "int g(int y) { return f(y); }\n",
}.freeze

# [stdout, stderr, status, the files after the run (name => bytes)] of CMD in a fresh copy of the samples at DIR
def sample_run(dir, cmd, env = {})
  FileUtils.rm_rf(dir)
  FileUtils.mkdir_p(dir)
  SAMPLES.each { |name, text| File.write(File.join(dir, name), text) }
  out, err, st = Open3.capture3(env, *cmd, chdir: dir, binmode: true)
  files = Dir.children(dir).sort.to_h { |f| [f, File.file?(File.join(dir, f)) ? File.binread(File.join(dir, f)) : :dir] }
  [out, err, st.exitstatus || 128 + st.termsig.to_i, files]
end

# NAME's executable and CRuby on its script agree on each argument list (ENV: the runs' environment)
def same_as_script(name, arg_lists, env = {})
  return unless NfcxxMrbbc.fresh?(name)

  script = File.join(NfcxxMrbbc::ROOT, "scripts", NfcxxMrbbc::HELPERS.fetch(name).script)
  Dir.mktmpdir("driver-mrbbc-#{name}") do |tmp|
    dir = File.join(tmp, "w")
    arg_lists.each do |args|
      # a first run may build a tool under build/ (weak-symbols, cuda-rewrite), with ninja's lines on its stderr: that run
      # is not compared
      sample_run(dir, [RbConfig.ruby, script, *args], env)
      a = sample_run(dir, [NfcxxMrbbc.exe_path(name), *args], env)
      b = sample_run(dir, [RbConfig.ruby, script, *args], env)
      diff = %w[stdout stderr status files].zip(a, b).reject { |_, x, y| x == y }.map(&:first)
      expect("#{name} #{args.join(" ")}", diff.empty?, "differs in #{diff.join(", ")} (status #{a[2]} vs #{b[2]})")
    end
  end
end

live = "--live=#{root}"
same_as_script("nfcxx-gcc-plan", [["--tabs", live, "hello.cpp", "-o", "h"], ["--tabs", live, "-c", "hello.c"],
                                  ["--tabs", live, "-O2", "-c", "hello.cpp", "-o", "x.o"], ["--tabs", live, "-fsanitize=foo", "hello.cpp"],
                                  ["--tabs", live]])
same_as_script("nfcxx-pathb", [["--tabs", "--checks", live, "--backend=default", "--", "hello.cpp", "-o", "h"],
                               ["--tabs", "--checks", live, "--backend=pathb", "--", "-c", "hello.c", "hello.cpp"],
                               ["--tabs", "--checks", live, "--backend=default", "--", "-fsanitize=address", "hello.cpp"],
                               ["--tabs", "--checks", live, "--backend=default", "--", "-std=c++98", "-c", "hello.cpp"],
                               ["--tabs", live, "--backend=other", "--", "hello.cpp"]])
# a plan of each kind the runner takes: ENV and ENV1, OUT and APP, CP, CAT, LN, a failed RUN with its CHECK, and a plan error
Dir.mktmpdir("driver-mrbbc-plans") do |plans|
  plan = lambda do |name, lines|
    path = File.join(plans, name)
    File.write(path, lines.map { |l| l.join("\t") + "\n" }.join)
    path
  end
  ok = plan.("ok", [%w[ENV A=1], %w[ENV1 B=2], %w[OUT out.txt], ["RUN", "sh", "-c", "echo $A $B; echo err >&2"],
                    %w[APP out.txt], %w[RUN echo more], %w[CP out.txt copy.txt], %w[CAT copy.txt], %w[LN -s copy.txt link.txt],
                    %w[RUN ls TMP], ["RUN", "sh", "-c", "exit 0"], %w[CHECK exit]])
  failed = plan.("failed", [["RUN", "sh", "-c", "echo before; exit 3"], %w[CHECK exit], %w[RUN echo never]])
  unchecked = plan.("unchecked", [["RUN", "sh", "-c", "exit 4"], %w[RUN echo never]])
  missing = plan.("missing", [%w[RUN /nonexistent/tool]])
  bad = plan.("bad", [%w[NOPE x]])
  nofile = plan.("nofile", [%w[CAT absent.txt]])
  nocopy = plan.("nocopy", [%w[CP absent.txt copy.txt]])
  same_as_script("nfcxx-run", [ok, failed, unchecked, missing, bad, nofile, nocopy, File.join(plans, "absent")].map { |p| ["--root=#{root}", "--plan=#{p}"] } +
                              [["--plan=#{ok}", "--", "x"], ["--bogus"]])
end
if File.executable?(File.join(root, "build/pathb/cmake/bin/cpfe"))
  same_as_script("pathb-dump", [["--ir", "hello.c"], ["--ir", "--ir-noinline", "-std=c++23", "hello.cpp"], ["hello.c"],
                                ["--ir", "-DX=1", "-ftrivial-auto-var-init=zero", "hello.c"], ["--ir", "bad.cpp"], ["-std=c99x", "hello.c"],
                                []])
  same_as_script("pathb-cc", [["-std=c11", "hello.c", "-o", "c.o"], ["-std=c++23", "hello.cpp", "-o", "cpp.o"],
                              ["--emitter=mruby", "hello.c", "-o", "m.o"], ["vec.cpp", "-o", "vec.o"], ["bad.cpp", "-o", "bad.o"], ["--emitter=nope", "hello.c"]])
end
same_as_script("gcc-cc", [["-c", "edg.c", "-o", "edg.o"], ["-c", "hello.c", "-o", "h.o"], ["-c", "hello.c"], ["-E", "hello.c"],
                          ["-c", "bad.cpp", "-o", "b.o"]])
same_as_script("pathb-ldrt", [[]])
same_as_script("pathb-ldrt", [[]], { "NFCXX_LDRT_X86" => "1" })
same_as_script("ehshim", [[]])
same_as_script("ehshim", [[]], { "NFCXX_EHSHIM" => "0" })

# pathb-ssa-build: the SSA route through the executable and through CRuby gives the same assembly, stderr and status on every
# IR of tests/pathb-ir and tests/pathb-ssa/cases under 300 KB (the larger ones take seconds each), with scripts/pathb-cc.rb's
# default --vectorize and with --no-opt
if NfcxxMrbbc.fresh?("pathb-ssa-build")
  require "open3"
  require "rbconfig"
  exe = NfcxxMrbbc.exe_path("pathb-ssa-build")
  qbe = "--qbe=#{PathbCg.path}"
  irs = Dir[File.join(root, "{tests/pathb-ir,tests/pathb-ssa/cases}/*.ir")].select { |ir| File.size(ir) < 300_000 }.sort
  Dir.mktmpdir("driver-mrbbc-ssa") do |dir|
    ruby_s = File.join(dir, "ruby.s")
    exe_s = File.join(dir, "exe.s")
    irs.each do |ir|
      [%w[--vectorize], %w[--no-opt]].each do |args|
        [ruby_s, exe_s].each { |s| FileUtils.rm_f(s) }
        _, err, st = Open3.capture3(RbConfig.ruby, File.join(root, "scripts/pathb-ssa-build"), qbe, *args, "-o", ruby_s, ir,
                                    binmode: true)
        got = NfcxxMrbbc.run(exe, [qbe, *args, "-o", exe_s, ir])
        same_s = File.exist?(ruby_s) ? File.exist?(exe_s) && File.binread(ruby_s) == File.binread(exe_s) : !File.exist?(exe_s)
        strip = ->(text) { text.gsub(%r{^\S*pathb-ssa-build: }, "") }
        expect("pathb-ssa-build #{args.join(' ')} #{File.basename(ir)}",
               got && same_s && got[2] == st.exitstatus && strip.call(got[1]) == strip.call(err),
               got ? "status #{got[2]} vs #{st.exitstatus}, assembly #{same_s ? 'same' : 'differs'}" : "not started")
      end
    end
  end
end

# The parts of a large unit (scripts/pathb-lto.rb --parts) go to the helper past its 1 MiB limit for a merged module too,
# under a Ruby with YJIT: a module of two parts of over 1 MiB of IR each runs no scripts/pathb-ssa-build (a -r file logs
# the name of every Ruby script that starts).
if NfcxxMrbbc.fresh?("pathb-ssa-build") && File.executable?(File.join(root, "build/pathb/cmake/bin/cpfe"))
  Dir.mktmpdir("driver-mrbbc-parts") do |dir|
    c, ir, log, mark = %w[p.c p.ir log mark.rb].map { |f| File.join(dir, f) }
    File.write(c, "long g[64];\n" + (0...1200).map do |i|
      "long f#{i}(long a, long b) { long s = 0; for (long j = 0; j < a; j++) { s += g[(j + #{i}) & 63] * b; " \
      "if (s > #{i}) s -= b; g[j & 63] = s; } return s + a * #{i} + b; }\n"
    end.join)
    File.write(mark, "File.write(#{log.dump}, File.basename($0) + \"\\n\", mode: \"a\")\n")
    dumped = system(RbConfig.ruby, File.join(root, "scripts/pathb-dump.rb"), "--ir", c, out: ir)
    env = { "RUBYOPT" => "-r#{mark}", "NFCXX_LTO_JOBS" => "2", "NFCXX_LTO_PARTITIONS" => "2", "NFCXX_RUBY_YJIT" => "1",
            "NFCXX_SSA_BUILD_MRBBC_MAX" => nil, "NFCXX_PATHB_SSA_BUILD_BACKEND" => nil }
    made = dumped && system(env, RbConfig.ruby, File.join(root, "scripts/pathb-lto.rb"), "--parts=#{ir}",
                            "--obj=#{File.join(dir, 'p.o')}", "--dir=#{File.join(dir, 'parts')}", "--")
    ran = File.exist?(log) ? File.readlines(log, chomp: true) : []
    sizes = Dir[File.join(dir, "parts/*.p[01].ir")].map { |f| File.size(f) }
    expect("parts of over 1 MiB of IR are compiled", made && sizes.size == 2 && sizes.min > 1024 * 1024, "parts #{sizes}")
    expect("... by the pathb-ssa-build helper", ran.include?("pathb-lto.rb") && !ran.include?("pathb-ssa-build"), ran.tally.inspect)
  end
end

puts "driver-mrbbc:#{$pass} passed, #{$fail} failed"
exit($fail.zero? ? 0 : 1)
