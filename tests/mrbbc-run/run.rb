# scripts/mrbbc-run (docs/notes/mrbbc-run.md): a script is compiled on its first run and its cached executable runs after
# that with no Ruby started (the launcher's fast path, checked by running with RUBY=/bin/false); arguments, stdin, $0 and the
# exit status pass through; an edit rebuilds, a touch does not; a script mrbbc refuses (or that evaluates a String) runs
# under CRuby and the refusal is remembered; MRBBC_RUN=ruby|mrbbc|background; a cache directory others can write is refused.
# Sections 1-9 run without the nfcast-rb host (MRBBC_RUN_NFCAST_RB names none). Then with one (built by MRBBC_RUN=interp
# into the test's directory): a first run is interpreted, with CRuby's output, $0 and status, while the native build goes
# on, and the next run is native; a refused script still runs under CRuby; a host that does not take the IR leaves the run
# to the native build.
#   ruby tests/mrbbc-run/run.rb   (needs what scripts/setup-mrbbc-scripts.sh needs; skips with 77 without a code generator or the gems,
#                                  MRBBC_RUN_TEST_REQUIRE=1 makes that a failure)
require "fileutils"
require "open3"
require "tmpdir"

root = File.expand_path("../..", __dir__)
RUN = File.join(root, "scripts/mrbbc-run")
unless system(File.join(root, "scripts/mrbbc-codegen"), "--check") && system("bundle", "exec", "ruby", "-e", "require 'prism'",
                                                                       chdir: root, out: File::NULL, err: File::NULL)
  puts "mrbbc-run: skipped (needs a code generator, above, and the bundler gems)"
  exit(ENV["MRBBC_RUN_TEST_REQUIRE"] == "1" ? 1 : 77)
end

$pass = 0
$fail = 0
def expect(label, ok, detail = nil)
  if ok then $pass += 1 else $fail += 1; puts "FAIL #{label}#{detail ? ": #{detail}" : ""}" end
end

Dir.mktmpdir("mrbbc-run-test") do |dir|
  cache = File.join(dir, "cache")
  # no nfcast-rb host until section 10: the runs below build first, as without the interpreter
  env = { "MRBBC_RUN_CACHE" => cache, "MRBBC_RUN" => nil, "MRBBC_RUN_VERBOSE" => nil, "RUBY" => nil,
          "MRBBC_RUN_NFCAST_RB" => File.join(dir, "no-host/nfcast-rb"), "NFCAST_RB_CACHE" => nil, "NFCAST_RB_TIER" => nil,
          "NFCAST_RB_TIER_AFTER" => nil, "NFCAST_RB_VERBOSE" => nil, "NFCAST_RB_STATS" => nil }
  run = lambda do |script, *args, extra: {}, stdin: "", chdir: dir|
    out, err, st = Open3.capture3(env.merge(extra), RUN, script, *args, stdin_data: stdin, chdir: chdir)
    [out, err, st.exitstatus]
  end
  cruby = lambda do |script, *args, stdin: "", chdir: dir|
    out, err, st = Open3.capture3(RbConfig.ruby, script, *args, stdin_data: stdin, chdir: chdir)
    [out, err, st.exitstatus]
  end
  entries = -> { Dir[File.join(cache, "*")].select { |e| File.file?(File.join(e, "program.stamp")) } }
  entry_of = ->(script) { entries.call.find { |e| File.read(File.join(e, "program.stamp")).include?(File.realpath(script)) } }

  prog = File.join(dir, "prog.rb")
  File.write(prog, <<~RUBY)
    def fib(n) = n < 2 ? n : fib(n - 1) + fib(n - 2)
    words = $stdin.read.split
    puts "fib(\#{ARGV[0]}) = \#{fib(ARGV[0].to_i)}; \#{words.size} words; \#{ARGV.drop(1).inspect}"
    exit ARGV[1].to_i if ARGV[1]
  RUBY

  # 1. first run: built, output and status as CRuby's
  first = run.call(prog, "20", "4", "x y", stdin: "a b c")
  expect("first run matches CRuby", first == cruby.call(prog, "20", "4", "x y", stdin: "a b c"), first.inspect)
  e = entry_of.call(prog)
  expect("first run made an entry with a native program",
         e && File.executable?(File.join(e, "program")) && !File.exist?(File.join(e, "refused")) &&
         File.binread(File.join(e, "program"), 4) == "\x7FELF".b)
  expect("cache directories are private", e && (File.stat(cache).mode & 0o077).zero? && (File.stat(e).mode & 0o077).zero?)

  # 1b. MRBBC_BACKEND=c: the program compiled as C, in an entry of its own, with the same output
  cenv = { "MRBBC_BACKEND" => "c" }
  viac = run.call(prog, "20", "4", "x y", stdin: "a b c", extra: cenv)
  expect("the C backend matches CRuby", viac == first, viac.inspect)
  expect("the C backend has its own entry", entries.call.size == 2 && File.executable?(File.join(e, "program")))
  hitc = run.call(prog, "15", stdin: "", extra: cenv.merge("RUBY" => "/bin/false"))
  expect("the C backend's hit runs without Ruby", hitc == ["fib(15) = 610; 0 words; []\n", "", 0], hitc.inspect)
  bad = run.call(prog, "1", extra: { "MRBBC_BACKEND" => "llvm", "MRBBC_RUN" => "mrbbc" })
  expect("an unknown backend is an error", bad[2] != 0 && bad[1].include?("MRBBC_BACKEND"), bad.inspect)

  # 2. cache hit: the launcher runs the program itself (a Ruby start would fail with RUBY=/bin/false)
  hit = run.call(prog, "15", stdin: "", extra: { "RUBY" => "/bin/false" })
  expect("hit runs without Ruby", hit == ["fib(15) = 610; 0 words; []\n", "", 0], hit.inspect)
  mtime = File.mtime(File.join(e, "program"))

  # 3. a touch without a change: the digest matches, no rebuild, and the fast path is back
  sleep 1.1 # the touch must be newer than the program (file times may have a resolution of a second)
  File.utime(Time.now, Time.now, prog)
  touched = run.call(prog, "10", extra: { "MRBBC_RUN_VERBOSE" => "1" })
  expect("touched script runs", touched[0] == "fib(10) = 55; 0 words; []\n" && touched[2].zero?, touched.inspect)
  expect("touched script is not rebuilt", !touched[1].include?("building") && File.mtime(File.join(e, "program")) != mtime)
  expect("touched script is fast again", run.call(prog, "10", extra: { "RUBY" => "/bin/false" })[2].zero?)

  # 4. an edit rebuilds
  File.write(prog, File.read(prog).sub("fib(\#{ARGV[0]}) =", "fib \#{ARGV[0]} ->"))
  edited = run.call(prog, "10", extra: { "MRBBC_RUN_VERBOSE" => "1" })
  expect("edited script is rebuilt", edited[1].include?("building") && edited[0] == "fib 10 -> 55; 0 words; []\n", edited.inspect)

  # 5. refused scripts run under CRuby, and the refusal is remembered (no rebuild, CRuby straight from the launcher)
  dyn = File.join(dir, "dyn.rb")
  File.write(dyn, "eval(\"puts 6 * 7\")\np ARGV\n")
  helper = File.join(dir, "helper.rb")
  File.write(helper, "def helper = 1\n")
  req = File.join(dir, "req.rb")
  File.write(req, "require_relative 'helper'\nputs helper\n")
  [dyn, req].each do |script|
    name = File.basename(script)
    out = run.call(script, "a", extra: { "MRBBC_RUN_VERBOSE" => "1" })
    expect("#{name}: runs under CRuby", out[0] == cruby.call(script, "a")[0] && out[2].zero?, out.inspect)
    expect("#{name}: says why", out[1].include?("cannot compile"), out[1])
    re = entry_of.call(script)
    expect("#{name}: refusal recorded", re && File.exist?(File.join(re, "refused")))
    again = run.call(script, "b", extra: { "MRBBC_RUN_VERBOSE" => "1" })
    expect("#{name}: refusal remembered", again[0] == cruby.call(script, "b")[0] && !again[1].include?("building"), again.inspect)
    forced = run.call(script, extra: { "MRBBC_RUN" => "mrbbc" })
    expect("#{name}: MRBBC_RUN=mrbbc fails", forced[2] == 1 && forced[1].include?("cannot compile"), forced.inspect)
  end
  expect("eval refusal names the eval", File.read(File.join(entry_of.call(dyn), "refused")).include?("eval of a String"))

  # 6. MRBBC_RUN=ruby makes no entry; an unknown mode is an error
  plain = File.join(dir, "plain.rb")
  File.write(plain, "puts :plain\n")
  out = run.call(plain, extra: { "MRBBC_RUN" => "ruby" })
  expect("MRBBC_RUN=ruby runs CRuby", out == ["plain\n", "", 0] && entry_of.call(plain).nil?, out.inspect)
  out = run.call(plain, extra: { "MRBBC_RUN" => "fast" })
  expect("bad MRBBC_RUN is an error", out[2] != 0 && out[1].include?("MRBBC_RUN must be"), out.inspect)

  # 7. background: this run is CRuby's, the build finishes on its own, and the next run is native
  bg = File.join(dir, "bg.rb")
  File.write(bg, "puts [1, 2, 3].sum\n")
  out = run.call(bg, extra: { "MRBBC_RUN" => "background" })
  expect("background run prints", out == ["6\n", "", 0], out.inspect)
  deadline = Time.now + 120
  sleep 0.2 until (be = entry_of.call(bg) rescue nil) || Time.now > deadline
  expect("background build finishes", be)
  out = run.call(bg, extra: { "RUBY" => "/bin/false" })
  expect("after the background build the run is native", out == ["6\n", "", 0], out.inspect)

  # 8. a cache directory another user could write to is not used
  open_dir = File.join(dir, "open")
  FileUtils.mkdir_p(open_dir)
  File.chmod(0o777, open_dir)
  out = run.call(plain, extra: { "MRBBC_RUN_CACHE" => open_dir })
  expect("open cache: CRuby runs the script", out == ["plain\n", "", 0] && Dir.empty?(open_dir), out.inspect)
  out = run.call(plain, extra: { "MRBBC_RUN_CACHE" => open_dir, "MRBBC_RUN" => "mrbbc" })
  expect("open cache: MRBBC_RUN=mrbbc fails", out[2] == 1 && out[1].include?("written by other users"), out.inspect)

  # 9. the launcher and the Ruby side agree on the entry's name
  require File.join(root, "scripts/mrbbc-run")
  expect("launcher and mrbbc-run.rb name the same entry", e && File.basename(e) == MrbbcRun.key(File.realpath(prog)))

  # 9b. $0 is the script as the command line names it, as CRuby's (the native program's argv[0])
  named = File.join(dir, "named.rb")
  File.write(named, "puts $0\nputs ARGV.inspect\n")
  run.call("named.rb", "a")
  out = run.call("named.rb", "b c", extra: { "RUBY" => "/bin/false" })
  expect("native $0 is the name given", out == cruby.call("named.rb", "b c") && out[0].start_with?("named.rb\n"), out.inspect)

  # 10. the nfcast-rb host: MRBBC_RUN=interp builds it (here, into the test's directory) and runs the script interpreted
  host = File.join(dir, "host/nfcast-rb")
  henv = { "MRBBC_RUN_NFCAST_RB" => host }
  out = run.call(prog, "12", "3", "y", stdin: "p q", extra: henv.merge("MRBBC_RUN" => "interp"))
  expect("interp builds the host", File.executable?(host) && File.file?("#{host}.stamp"))
  expect("interp matches CRuby", out == cruby.call(prog, "12", "3", "y", stdin: "p q"), out.inspect)

  # 11. a first run is interpreted (CRuby's output, $0, ARGV, stdin, status), the native build goes on behind it, and the
  # next run is the native program's
  it = File.join(dir, "it.rb")
  File.write(it, <<~RUBY)
    def fib(n) = n < 2 ? n : fib(n - 1) + fib(n - 2)
    x = 0.5
    300.times { |i| x = x * 1.5 / 1.25 + (i % 7) - 0.25 if x < 1000.0 }
    words = $stdin.read.split
    puts $0, ARGV.inspect, fib(18), x.round(3), words.size
    raise "boom" if ARGV[0] == "raise"
    exit ARGV[0].to_i
  RUBY
  first = run.call("it.rb", "5", "z", stdin: "one two", extra: henv.merge("MRBBC_RUN_VERBOSE" => "1"))
  expect("first run is interpreted", first[1].include?("in nfcast-rb"), first[1])
  expect("interpreted run matches CRuby", first[0] == cruby.call("it.rb", "5", "z", stdin: "one two")[0] && first[2] == 5,
         first.inspect)
  ie = File.join(cache, MrbbcRun.key(File.realpath(it))) # no stamp yet: entry_of does not find it
  expect("the entry keeps the IR", ie && File.file?(File.join(ie, "program.ir")))
  # the build writes the stamp last
  deadline = Time.now + 180
  sleep 0.2 until (ie && File.exist?(File.join(ie, "program.stamp"))) || Time.now > deadline
  native = run.call("it.rb", "5", "z", stdin: "one two", extra: henv.merge("RUBY" => "/bin/false"))
  expect("then the run is native, with the same output", native == first.then { |o, _, st| [o, "", st] }, native.inspect)
  expect("the native program is an executable", ie && File.binread(File.join(ie, "program"), 4) == "\x7FELF".b)
  # an uncaught exception: the same message and status interpreted and native
  raised = run.call("it.rb", "raise", extra: henv.merge("MRBBC_RUN" => "interp"))
  raised_native = run.call("it.rb", "raise", extra: henv)
  expect("an exception is the same interpreted and native", raised == raised_native && raised[2] == 1 &&
         raised[1].start_with?("it.rb: boom"), [raised, raised_native].inspect)
  out = run.call("it.rb", "0", extra: henv.merge("MRBBC_RUN" => "interp", "MRBBC_RUN_VERBOSE" => "1"))
  expect("MRBBC_RUN=interp runs the interpreter, not the program", out[1].include?("in nfcast-rb") && out[2].zero?, out.inspect)

  # 12. a script mrbbc refuses runs under CRuby even with the host
  dyn2 = File.join(dir, "dyn2.rb")
  File.write(dyn2, "eval(\"puts 6 * 7\")\np ARGV\n")
  out = run.call(dyn2, "a", extra: henv.merge("MRBBC_RUN_VERBOSE" => "1"))
  expect("refused with the host: CRuby", out[0] == cruby.call(dyn2, "a")[0] && out[1].include?("cannot compile"), out.inspect)

  # 13. background with the host is interpreted too
  bg2 = File.join(dir, "bg2.rb")
  File.write(bg2, "puts [1, 2, 3].sum * 2\n")
  out = run.call(bg2, extra: henv.merge("MRBBC_RUN" => "background", "MRBBC_RUN_VERBOSE" => "1"))
  expect("background with the host is interpreted", out[0] == "12\n" && out[1].include?("in nfcast-rb"), out.inspect)

  # 14. a host that does not take the IR (nfcast-rb --check fails): auto builds and runs native, interp fails
  fake = File.join(dir, "fake/nfcast-rb")
  FileUtils.mkdir_p(File.dirname(fake))
  File.write(fake, "#!/bin/sh\necho 'nfcast-rb: unsupported' >&2\nexit 2\n")
  File.chmod(0o755, fake)
  FileUtils.cp("#{host}.stamp", "#{fake}.stamp") # the stamp lists the host's inputs, not the executable
  fb = File.join(dir, "fb.rb")
  File.write(fb, "puts :fallback\n")
  out = run.call(fb, extra: { "MRBBC_RUN_NFCAST_RB" => fake, "MRBBC_RUN_VERBOSE" => "1" })
  expect("unusable host: auto builds", out[0] == "fallback\n" && out[1].include?("nfcast-rb cannot run") &&
         out[1].include?("building"), out.inspect)
  File.write(fb, "puts :fallback2\n")
  out = run.call(fb, extra: { "MRBBC_RUN_NFCAST_RB" => fake, "MRBBC_RUN" => "interp" })
  expect("unusable host: interp fails", out[2] == 1 && out[1].include?("nfcast-rb cannot run"), out.inspect)

  # 15. without a host: no interpreted run (the sections above ran so), and verbose says why
  nh = File.join(dir, "nh.rb")
  File.write(nh, "puts :nohost\n")
  out = run.call(nh, extra: { "MRBBC_RUN_VERBOSE" => "1" })
  expect("no host: built and run native", out[0] == "nohost\n" && out[1].include?("not built") &&
         out[1].include?("building"), out.inspect)
end

puts "mrbbc-run: #{$pass} passed, #{$fail} failed"
exit($fail.zero? ? 0 : 1)
