# frozen_string_literal: true

# mruby 4.1's brace-less interpolation, opt in (MrbcRb.embedded_vars: with_options(embedded_vars: true), `mrbc_rb --mruby41`,
# run_mrbc's embedded_vars). Off, `"#@a"` stays the fork's three characters (golden_test.rb checks those bytes against the
# fork's mrbc). On, each literal compiles to exactly the bytes of the same literal with `#{...}` around the variable, which
# is what mruby 4.1.0's mrbc does with them.
#   bundle exec ruby bc2cpp/tools/mrbc_rb/embedded_vars_test.rb      (no oracle needed)
#   MRUBY41=<mruby 4.1 bin dir> ...   also runs the programs' .mrb on that mruby and compares with it running the source

require 'rbconfig'
require 'shellwords'
require 'stringio'
require 'tmpdir'
require_relative 'cli'
require_relative 'codedump'
require_relative '../bc2cpp/irep'

failures = 0
checks = 0
check = lambda do |ok, what|
  checks += 1
  next if ok

  failures += 1
  puts "FAIL #{what}"
end

on = ->(src) { MrbcRb.with_options(embedded_vars: true) { MrbcRb.compile(src, 't.rb') } }
off = ->(src) { MrbcRb.compile(src, 't.rb') }
both = ->(src) { MrbcRb.with_options(embedded_vars: true, it_param: true) { MrbcRb.compile(src, 't.rb') } }

# On: the `#@a` literal is the `#{@a}` literal, byte for byte; off (the default): no variable is read, the text is plain.
# The first line sets the variables so that MRUBY41 has something to print.
SETUP = "@a = 1; @@c = 2 rescue nil; $g = 3; 'xay' =~ /a/\n"
# Single quotes: `#@a` in this file's own double-quoted strings would interpolate. NL is a newline.
same_as_braced = [
  ['"#@a"', '"#{@a}"'],
  ['"x#@a y"', '"x#{@a} y"'],
  ['"#@a#@a"', '"#{@a}#{@a}"'],
  ['"#$g"', '"#{$g}"'],
  ['"#$~"', '"#{$~}"'],
  ['"#$1"', '"#{$1}"'],
  ['"#$`|#$\'"', '"#{$`}|#{$\'}"'],
  ['"#@a-#{1 + 1}-#$g"', '"#{@a}-#{1 + 1}-#{$g}"'],
  [':"s#@a"', ':"s#{@a}"'],
  ['`echo #@a`', '`echo #{@a}`'],
  ['/r#@a/', '/r#{@a}/'],
  ['/r#@a/i', '/r#{@a}/i'],
  ['%W[a#@a b #$g]', '%W[a#{@a} b #{$g}]'],
  ['%I[a#@a b]', '%I[a#{@a} b]'],
  ['<<ENLx#@aNLE', '<<ENLx#{@a}NLE'],
  ['<<~ENL  x#@aNL    y#$gNLE', '<<~ENL  x#{@a}NL    y#{$g}NLE'],
  ['<<-ENL#@aNL  E', '<<-ENL#{@a}NL  E'],
  ['p "#@a", "#$g"', 'p "#{@a}", "#{$g}"'],
  ['[1].map { |v| "#@a#{v}" }', '[1].map { |v| "#{@a}#{v}" }'],
  ['def m = "#@a"; m', 'def m = "#{@a}"; m'],
  ['class C; @@c = 4; def self.m = "#@@c"; end; C.m', 'class C; @@c = 4; def self.m = "#{@@c}"; end; C.m'],
  ['x = 1; "#@a" if x', 'x = 1; "#{@a}" if x']
].to_h { |a, b| [a.gsub('NL', "\n"), b.gsub('NL', "\n")] }
listing = ->(image) { MrbcRb::Codedump.listing(MrbcRb::RiteDump.parse(image)) }
reads = /\b(GETIV|GETCV|GETGV)\b/ # SETUP reads no variable
same_as_braced.each do |src, braced|
  prog = SETUP + src + "\n"
  check.call(on.call(prog) == off.call(SETUP + braced + "\n"), "on: #{src.inspect} != #{braced.inspect}")
  check.call(listing.call(on.call(prog)).match?(reads), "on: #{src.inspect} reads no variable")
  check.call(!listing.call(off.call(prog)).match?(reads), "off: #{src.inspect} reads a variable (the fork reads plain text)")
  check.call(MrbcRb.with_options(embedded_vars: false) { MrbcRb.compile(prog, 't.rb') } == off.call(prog), "embedded_vars: false: #{src.inspect}")
end

# Not an interpolation in either mode: single quotes, %w/%i, an escaped `#`, `#@` before a non-name, `#` then a digit.
unchanged = ['\'#@a\'', '%w[#@a]', '%i[#@a]', '"\#@a"', '"#@ "', '"#@1"', '"#$ "', '"#a"', '"#{@a}"', "# \"\#@a\"\n1",
             '"plain"'].map { "#{_1}\n" }
unchanged.each do |src|
  check.call(on.call(src) == off.call(src), "on changes #{src.inspect}")
end

# The two 4.1 additions together (--mruby41): `it` and `#@a` in one block.
check.call(both.call('foo { "#@a#{it}" }' + "\n") == off.call('foo { "#{@a}#{_1}" }' + "\n"), 'on with it_param')

# Several files as one program (compile_files): each file is rewritten, and the line table is that of the braced form.
files = [['"#@a"' + "\n", 'a.rb'], ["x = 1\n" + '"#$g"' + "\n", 'b.rb']]
braced_files = [['"#{@a}"' + "\n", 'a.rb'], ["x = 1\n" + '"#{$g}"' + "\n", 'b.rb']]
check.call(MrbcRb.with_options(embedded_vars: true) { MrbcRb.compile_files(files) } == MrbcRb.compile_files(braced_files), 'on: compile_files')
check.call(MrbcRb.compile_files(files) != MrbcRb.compile_files(braced_files), 'off: compile_files')

# The command line: --mruby41 turns on both additions; nothing is handed to the real mrbc then.
Dir.mktmpdir('mrbc_rb_embedded_vars') do |dir|
  src = File.join(dir, 'e.rb')
  File.write(src, '@a = [1, 2].map { it * 2 }' + "\n" + 'puts "#@a"' + "\n")
  cli = lambda do |*args, env: {}|
    out = StringIO.new
    err = StringIO.new
    status = MrbcRb::Cli.run(args, stdin: StringIO.new, stdout: out, stderr: err, env: env, prog: 'mrbc_rb')
    [status, out.string, err.string]
  end
  status, out, = cli.call('--mruby41', '-g', '-o', '-', src)
  check.call(status.zero? && out.b == MrbcRb.compile('@a = [1, 2].map { _1 * 2 }' + "\n" + 'puts "#{@a}"' + "\n", src), 'cli --mruby41 bytes')
  status, out, = cli.call('-g', '-o', '-', src)
  check.call(status.zero? && out.b == MrbcRb.compile(File.read(src), src), 'cli without --mruby41 bytes')
  status, out, = cli.call('--help')
  check.call(status.zero? && out.include?('--mruby41') && out.include?('"#@ivar"'), 'cli --help lists --mruby41')
  File.write(src, '"#@a"' + "\nBEGIN { 1 }\n") # a construct the emitter does not cover
  marker = File.join(dir, 'fallback-ran')
  fake = File.join(dir, 'mrbc')
  File.write(fake, "#!/bin/sh\ntouch #{marker}\nexit 0\n")
  File.chmod(0o755, fake)
  status, _, err = cli.call('--mruby41', '-o', File.join(dir, 'x.mrb'), src, env: { 'MRBC_FALLBACK' => fake })
  check.call(status == 1 && err.include?('with --mruby41 there is no fallback') && !File.exist?(marker),
             "cli --mruby41 must not fall back: #{status} #{err}")
end

# bc2cpp's seam (irep.rb): mrbc_rb_image takes embedded_vars; run_mrbc passes it only outside the byte checks.
Dir.mktmpdir('mrbc_rb_embedded_vars_seam') do |dir|
  src = File.join(dir, 'e.rb')
  File.write(src, "@a = 1\n" + '"#@a"' + "\n")
  with, = mrbc_rb_image([src], embedded_vars: true)
  without, = mrbc_rb_image([src])
  check.call(with.image == MrbcRb.with_options(embedded_vars: true) { MrbcRb.compile(File.read(src), src) }, 'mrbc_rb_image embedded_vars: true')
  check.call(without.image == MrbcRb.compile(File.read(src), src), 'mrbc_rb_image default')
  saved = ENV.to_h.slice('BC2CPP_MRBC_RB', 'BC2CPP_NO_MRBC')
  begin
    ENV['BC2CPP_NO_MRBC'] = '1'
    ENV.delete('BC2CPP_MRBC_RB')
    check.call(run_mrbc([src], 'e', dir, embedded_vars: true).bytes == with.image, 'run_mrbc embedded_vars: true in the default mode')
    check.call(run_mrbc([src], 'e', dir).bytes == without.image, 'run_mrbc default')
    fake = File.join(dir, 'mrbc')
    File.write(fake, "#!/bin/sh\nexec #{RbConfig.ruby.shellescape} #{File.join(__dir__, 'bin/mrbc_rb').shellescape} \"$@\"\n")
    File.chmod(0o755, fake)
    ENV.delete('BC2CPP_NO_MRBC')
    ENV['BC2CPP_MRBC_RB'] = 'verify'
    check.call(run_mrbc([src], 'e', dir, mrbc: fake, embedded_vars: true).bytes == without.image,
               'run_mrbc embedded_vars in verify mode keeps the plain text')
  ensure
    %w[BC2CPP_MRBC_RB BC2CPP_NO_MRBC].each { |k| saved.key?(k) ? ENV[k] = saved[k] : ENV.delete(k) }
  end
end

# MRUBY41: mruby 4.1 reads the same RITE 04.00 format, so the emitter's .mrb of each program (its last value printed with
# p) must print what that mruby prints running the source itself.
if (bin = ENV.fetch('MRUBY41', '')) != ''
  mruby = File.join(bin, 'mruby')
  Dir.mktmpdir('mrbc_rb_embedded_vars_41') do |dir|
    same_as_braced.each_key.with_index do |src, i|
      next if src.include?('`') # no shell

      prog = "#{SETUP}v = begin\n#{src}\nend\np v\n"
      rb = File.join(dir, "p#{i}.rb")
      mrb = File.join(dir, "p#{i}.mrb")
      File.write(rb, prog)
      File.binwrite(mrb, MrbcRb.with_options(embedded_vars: true) { MrbcRb.compile(prog, rb) })
      want = IO.popen([mruby, rb], err: %i[child out], &:read)
      got = IO.popen([mruby, '-b', mrb], err: %i[child out], &:read)
      check.call(want == got && !want.include?('Error'), "MRUBY41: #{src.inspect}: source #{want.inspect}, .mrb #{got.inspect}")
    end
  end
end

puts "mrbc_rb embedded_vars: #{checks} checks, #{failures} failures"
exit(failures.zero? ? 0 : 1)
