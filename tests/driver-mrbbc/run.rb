# The driver's compiled helpers (scripts/nfcxx-mrbbc.rb): the launchers' freshness check (scripts/nfcxx-mrbbc-fresh.sh) agrees
# with the driver's, a helper goes stale when a compiler input changes (its stamp), the check is cheap, and with each helper
# built, the driver's three hooks give the same answers through the executable as through the in-process Ruby.
#   ruby tests/driver-mrbbc/run.rb        (NFCXX_DRIVER_MRBBC_REQUIRE=1: a helper that is not built fails, else it is skipped)
root = File.expand_path("../..", __dir__)
require File.join(root, "scripts/nfcxx-body")
require File.join(root, "scripts/nfcxx-setup")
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
  outside = File.join(tree, "outside-tool")          # an input given by absolute path (an overridden QBE)
  inputs = %w[scripts/a.rb bc2cpp/tools/bc2cpp/b.rb build/qbe/qbe] + [outside]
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
  [["a newer source", "scripts/a.rb", 20], ["a newer compiler file", "bc2cpp/tools/bc2cpp/b.rb", 20],
   ["a newer QBE", "build/qbe/qbe", 20], ["a newer input outside the tree", outside, 20],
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
  File.write(File.join(tree, "build/qbe/qbe"), "another QBE")
  expect("up_to_date! with another QBE", !NfcxxMrbbc.up_to_date!(exe, ["test"], tree))
end

# 1b. the real stamps: each built helper's stamp lists its sources and the compiler's inputs, and in a copy of those inputs
# (times kept) the helper is fresh, touching a bc2cpp tool source or the QBE executable makes it stale, and touching a file the
# build does not read (another bc2cpp file) does not. The check's cost on the driver's hot path is measured.
NfcxxMrbbc::HELPERS.each_key do |name|
  exe = NfcxxMrbbc.exe_path(name)
  inputs = NfcxxMrbbc.stamp_inputs(exe)
  next unless inputs && NfcxxMrbbc.fresh?(name)
  qbe = NfcxxMrbbc.stamp_name(ENV.fetch("QBE", File.join(root, "build/qbe/qbe")))
  missing = NfcxxMrbbc.sources(name) + %w[scripts/nfcxx-mrbbc.rb scripts/setup-mrbbc-scripts.rb bc2cpp/tools/bc2cpp/bc2cpp.rb
                                           bc2cpp/tools/script_world/mrbbc_build.rb scripts/pathb-qbe-emit.rb
                                           tests/mrbbc/runtime/mrbrt.c build/mrbbc/mrbbc_lower tools/mrbbc/mrb_lower.cpp
                                           Gemfile.lock] + [qbe] - inputs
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
    copied_qbe = qbe.start_with?("/") ? nil : File.join(tree, qbe)
    texe = File.join(tree, "build/mrbbc-scripts", name)
    FileUtils.mkdir_p(File.dirname(texe))
    FileUtils.cp(exe, texe, preserve: true)
    FileUtils.cp(NfcxxMrbbc.stamp_path(exe), NfcxxMrbbc.stamp_path(texe), preserve: true)
    agree("#{name}: untouched", tree, texe, true)
    later = File.mtime(texe) + 1
    [["a bc2cpp tool source (#{tool})", File.join(tree, tool), false], ["the QBE executable", copied_qbe, false],
     ["a bc2cpp file the build did not read (#{unread})", unread && File.join(tree, unread), true]].each do |label, path, want|
      next unless path
      old = File.mtime(path)
      File.utime(later, later, path)
      agree("#{name}: touching #{label}", tree, texe, want)
      File.utime(old, old, path)
    end
    agree("#{name}: untouched again", tree, texe, true)
  end
  n = 2000
  start = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  n.times { NfcxxMrbbc.fresh?(name) }
  us = (Process.clock_gettime(Process::CLOCK_MONOTONIC) - start) * 1e6 / n
  puts format("fresh?(%s): %.1f us (%d inputs)", name, us, inputs.size)
  # the budget is well under a millisecond; the bound leaves room for a loaded CI runner
  expect("#{name}: fresh? costs under 1 ms", us < 1000, format("%.1f us", us))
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

puts "driver-mrbbc: #{$pass} passed, #{$fail} failed"
exit($fail.zero? ? 0 : 1)
