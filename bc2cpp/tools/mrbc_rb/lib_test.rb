# frozen_string_literal: true

# The library entry points: the irep tree MrbcRb.compile_result builds from the emitter's data must equal what RiteDump.parse
# reads back from the image (so the C dumps and the listing can use the tree), CDump.dump of it must equal the bytes-based
# path, and MrbcRb::Cli.run must work in-process (StringIO streams, an env hash, no spawn for covered inputs).
#   bundle exec ruby -w bc2cpp/tools/mrbc_rb/lib_test.rb      (no oracle needed)

require 'stringio'
require 'tmpdir'
require_relative 'cli'
require_relative 'file_syms'

D = MrbcRb::RiteDump
failures = 0
check = lambda do |ok, what|
  next if ok

  failures += 1
  puts "FAIL #{what}"
end

root = File.expand_path('../..', __dir__)
sets = Dir.glob('**/*.rb', base: root).reject { |f| f.end_with?('_test.rb') }.sort.map { |f| [File.join(root, f)] }
n = 0
sets.each do |paths|
  srcs = paths.map { |p| [File.binread(p), p] }
  res = begin
    MrbcRb.compile_files_result(srcs)
  rescue MrbcRb::Error
    next
  end
  n += 1
  parsed = D.parse(res.image)
  check.call(res.tree == parsed, "tree != parse(image) #{paths.first}")
  check.call(D.parse(MrbcRb.compile_files(srcs)) == parsed, "compile_files #{paths.first}")
  fs = MrbcRb::FileSyms.ids(srcs)
  [[true, true], [false, true], [true, false]].each do |debug, lvar|
    from_tree = MrbcRb::CDump.dump(MrbcRb::CDump.strip(res.tree, debug: debug, lvar: lvar), 'sym', file_syms: fs)
    from_bytes = D.cstruct(D.strip(res.image, debug: debug, lvar: lvar), 'sym', file_syms: fs)
    check.call(from_tree == from_bytes, "CDump.dump != cstruct(image) #{paths.first} debug=#{debug} lvar=#{lvar}")
  end
end
puts "tree == parse(image) and CDump.dump == cstruct(image): #{n} inputs"

# Multi-file boundary tails: a trailing comment that ends in `word:` cannot merge with the next file, and a file that
# ends in a complete write (a constant path, a call or an index assignment) concatenates; a real trailing label still
# refuses. Needs no oracle: the emitter must take the files itself.
Dir.mktmpdir('mrbc_rb_lib_multi') do |dir|
  files = {
    'modeline.rb' => "x = 1\n# vim: set shiftwidth=2 tabstop=8 expandtab:\n",
    'path_write.rb' => "A::B = 1\n",
    'call_write.rb' => "Rails.application.config.filter_parameters += %i[\n  password\n]\n",
    'index_write.rb' => "h = {}\nh[:k] ||= 1\n"
  }.each { |name, src| File.write(File.join(dir, name), src) }
  tail = File.join(dir, 'tail.rb')
  File.write(tail, "p x\n")
  paths = files.keys.map { |name| File.join(dir, name) } + [tail]
  image = begin
    MrbcRb.compile_files(paths.map { |p| [File.binread(p), p] })
  rescue MrbcRb::Error => e
    check.call(false, "boundary tails refused: #{e.message}")
    nil
  end
  check.call(!image.nil? && !image.empty?, 'boundary tails concatenate')
  hazard = [File.join(dir, 'hazard.rb'), tail]
  File.write(hazard.first, "foo a:\n")
  begin
    MrbcRb.compile_files(hazard.map { |p| [File.binread(p), p] })
    check.call(false, 'a trailing label concatenates')
  rescue MrbcRb::Unsupported => e
    check.call(e.message == 'a pair without a value at the end of a file', "trailing label: #{e.message}")
  end
end

Dir.mktmpdir('mrbc_rb_lib') do |dir|
  a = File.join(dir, 'a.rb')
  File.write(a, "x = 1\ndef f(v); v + x; end\n")
  run = lambda do |env, *args|
    out = StringIO.new
    err = StringIO.new
    st = MrbcRb::Cli.run(args, stdin: StringIO.new, stdout: out, stderr: err, env: env, prog: 'PROG')
    [st, out.string, err.string]
  end
  st, out, = run.call({}, '-Bsym', '-S', '-s', '-o-', a)
  check.call(st.zero? && out.include?('static') && out.include?('sym_irep_0'), 'Cli.run -B -S')
  st, out, = run.call({}, '-g', '-o-', a)
  check.call(st.zero? && out == MrbcRb.compile(File.binread(a), a), 'Cli.run -g -o-')
  st, out, = run.call({ 'MRBC_RB_VERSION' => 'v9' }, '--version')
  check.call(st.zero? && out == "v9\n", 'Cli.run --version uses env')
  st, _, err = run.call({}, '--verbose', '-o-', a)
  check.call(st == 1 && err.include?('MRBC_FALLBACK'), 'Cli.run without fallback fails')
  fake = File.join(dir, 'fake_mrbc')
  File.write(fake, "#!/bin/sh\necho out-from-fake\necho err-from-fake >&2\nexit 3\n")
  File.chmod(0o755, fake)
  st, out, err = run.call({ 'MRBC_FALLBACK' => fake }, '--verbose', '-o-', a)
  check.call(st == 3 && out == "out-from-fake\n" && err == "err-from-fake\n", 'Cli.run fallback passes output and status on')
  st, = run.call({}, '-o-', File.join(dir, 'missing.rb'))
  check.call(st == 1, 'Cli.run missing input')
end

puts failures.zero? ? 'all library checks pass' : "#{failures} library problem(s)"
exit(failures.zero? ? 0 : 1)
