# scripts/mrbbc-run (docs/notes/mrbbc-run.md): a script is compiled on its first run and its cached executable runs after
# that with no Ruby started (the launcher's fast path, checked by running with RUBY=/bin/false); arguments, stdin and the exit
# status pass through; an edit rebuilds, a touch does not; a script mrbbc refuses (or that evaluates a String) runs under
# CRuby and the refusal is remembered; MRBBC_RUN=ruby|mrbbc|background; a cache directory others can write is refused.
#   ruby tests/mrbbc-run/run.rb   (needs what scripts/setup-mrbbc-scripts.sh needs; skips with 77 without QBE or the gems,
#                                  MRBBC_RUN_TEST_REQUIRE=1 makes that a failure)
require "fileutils"
require "open3"
require "tmpdir"

root = File.expand_path("../..", __dir__)
RUN = File.join(root, "scripts/mrbbc-run")
unless File.executable?(File.join(root, "build/qbe/qbe")) && system("bundle", "exec", "ruby", "-e", "require 'prism'",
                                                                       chdir: root, out: File::NULL, err: File::NULL)
  puts "mrbbc-run: skipped (needs QBE, scripts/setup-qbe.sh, and the bundler gems)"
  exit(ENV["MRBBC_RUN_TEST_REQUIRE"] == "1" ? 1 : 77)
end

$pass = 0
$fail = 0
def expect(label, ok, detail = nil)
  if ok then $pass += 1 else $fail += 1; puts "FAIL #{label}#{detail ? ": #{detail}" : ""}" end
end

Dir.mktmpdir("mrbbc-run-test") do |dir|
  cache = File.join(dir, "cache")
  env = { "MRBBC_RUN_CACHE" => cache, "MRBBC_RUN" => nil, "MRBBC_RUN_VERBOSE" => nil, "RUBY" => nil }
  run = lambda do |script, *args, extra: {}, stdin: ""|
    out, err, st = Open3.capture3(env.merge(extra), RUN, script, *args, stdin_data: stdin)
    [out, err, st.exitstatus]
  end
  cruby = lambda do |script, *args, stdin: ""|
    out, err, st = Open3.capture3(RbConfig.ruby, script, *args, stdin_data: stdin)
    [out, err, st.exitstatus]
  end
  entries = -> { Dir[File.join(cache, "*")].select { |e| File.directory?(e) } }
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
end

puts "mrbbc-run: #{$pass} passed, #{$fail} failed"
exit($fail.zero? ? 0 : 1)
