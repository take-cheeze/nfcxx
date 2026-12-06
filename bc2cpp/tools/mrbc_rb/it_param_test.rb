# frozen_string_literal: true

# The opt-in implicit block parameter (MrbcRb.it_param: with_options(it_param: true), `mrbc_rb --it-param`, run_mrbc's
# it_param). Off, a block's `it` stays the fork's call of the method `it` (golden_test.rb checks those bytes against the
# fork's mrbc). On, an `it` block compiles to exactly the bytes of the same block with `_1` (one required parameter named
# _1), and what Prism resolves to something else (a local variable named it, `self.it`, `it` in a def) does not change.
#   bundle exec ruby bc2cpp/tools/mrbc_rb/it_param_test.rb      (no oracle needed)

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

on = ->(src) { MrbcRb.with_options(it_param: true) { MrbcRb.compile(src, 't.rb') } }
off = ->(src) { MrbcRb.compile(src, 't.rb') }
listing = ->(image) { MrbcRb::Codedump.listing(MrbcRb::RiteDump.parse(image)) }
it_send = /SEND\S*\s+R\d+\s+:it\b/

# On: the `it` block is the `_1` block, byte for byte.
same_as_numbered = {
  "[1, 2].map { it * 2 }\n" => "[1, 2].map { _1 * 2 }\n",
  "foo { it }\n" => "foo { _1 }\n",
  "foo { it + it }\n" => "foo { _1 + _1 }\n",
  "foo { x = it; x }\n" => "foo { x = _1; x }\n",
  "foo { [it].each { |y| y } }\n" => "foo { [_1].each { |y| y } }\n",
  "x = -> { it }\n" => "x = -> { _1 }\n",
  "-> { it + 1 }.call(2)\n" => "-> { _1 + 1 }.call(2)\n",
  "foo { \"\#{it}\" }\n" => "foo { \"\#{_1}\" }\n",
  "foo { bar { it } }\n" => "foo { bar { _1 } }\n", # the inner block's own parameter
  "[[1, 2]].each_with_index.map { it }\n" => "[[1, 2]].each_with_index.map { _1 }\n",
  "def it = 1\nfoo { it }\n" => "def it = 1\nfoo { _1 }\n", # a method named it does not win (CRuby 3.4)
  "class C\n  def m(a)\n    a.map { it.to_s }\n  end\nend\n" => "class C\n  def m(a)\n    a.map { _1.to_s }\n  end\nend\n"
}
same_as_numbered.each do |src, numbered|
  check.call(on.call(src) == off.call(numbered), "on: #{src.inspect} != #{numbered.inspect}")
  check.call(!listing.call(on.call(src)).match?(it_send), "on: #{src.inspect} still sends :it")
  check.call(listing.call(off.call(src)).match?(it_send), "off: #{src.inspect} does not send :it")
end

# Nested `it` blocks (a `_1` in both is a syntax error): each block takes one parameter and reads its own, never the
# outer block's (no GETUPVAR).
["foo { it; bar { it } }\n", "foo { it.bar { it } }\n"].each do |src|
  text = listing.call(on.call(src))
  check.call(text.scan("ENTER\t\t1:0:0:0:0:0:0:0 (0x40000)").size == 2 && !text.include?('GETUPVAR') && !text.match?(it_send),
             "on: #{src.inspect} nested blocks:\n#{text}")
end

# Off is the default, and the option off is the default.
same_as_numbered.each_key do |src|
  check.call(MrbcRb.with_options(it_param: false) { MrbcRb.compile(src, 't.rb') } == off.call(src), "it_param: false: #{src.inspect}")
end

# On, a block with an `it` block parameter has arity 1 in the ENTER (one required) and _1 as its local.
image = on.call("-> { it }\n")
check.call(listing.call(image).include?("ENTER\t\t1:0:0:0:0:0:0:0 (0x40000)"), 'on: -> { it } enters one required parameter')
check.call(listing.call(image).include?('R1:_1'), 'on: -> { it } names its local _1')

# Not the block's parameter, so unchanged by the option: a local variable named it (the block's own or an enclosing
# scope's), an explicit receiver, an `it` in a def inside a block, a block with ordinary parameters and no `it`.
unchanged = [
  "it = 3\nfoo { it }\n",
  "foo { it = 5; it }\n",
  "foo { it = 5 if false; it }\n",
  "foo { self.it }\n",
  "foo { def m = it }\n",
  "foo { |x| x }\n",
  "foo { _1 }\n",
  "it\n"
]
unchanged.each do |src|
  check.call(on.call(src) == off.call(src), "on changes #{src.inspect}")
end

# Several files as one program (compile_files): each file's `it` blocks are rewritten.
files = [["foo { it }\n", 'a.rb'], ["bar { it * 2 }\n", 'b.rb']]
numbered_files = [["foo { _1 }\n", 'a.rb'], ["bar { _1 * 2 }\n", 'b.rb']]
check.call(MrbcRb.with_options(it_param: true) { MrbcRb.compile_files(files) } == MrbcRb.compile_files(numbered_files), 'on: compile_files')
check.call(MrbcRb.compile_files(files) != MrbcRb.compile_files(numbered_files), 'off: compile_files')

# The command line: --it-param is the option; with it nothing is handed to the real mrbc (it would compile the call).
Dir.mktmpdir('mrbc_rb_it_param') do |dir|
  src = File.join(dir, 'it.rb')
  File.write(src, "[1, 2].map { it * 2 }\n")
  cli = lambda do |*args, env: {}|
    out = StringIO.new
    err = StringIO.new
    status = MrbcRb::Cli.run(args, stdin: StringIO.new, stdout: out, stderr: err, env: env, prog: 'mrbc_rb')
    [status, out.string, err.string]
  end
  status, out, = cli.call('--it-param', '-g', '-o', '-', src)
  check.call(status.zero? && out.b == MrbcRb.with_options(it_param: true) { MrbcRb.compile(File.read(src), src) }, 'cli --it-param bytes')
  status, out, = cli.call('-g', '-o', '-', src)
  check.call(status.zero? && out.b == MrbcRb.compile(File.read(src), src), 'cli without --it-param bytes')
  File.write(src, "foo { it }\nBEGIN { 1 }\n") # a construct the emitter does not cover
  marker = File.join(dir, 'fallback-ran')
  fake = File.join(dir, 'mrbc')
  File.write(fake, "#!/bin/sh\ntouch #{marker}\nexit 0\n")
  File.chmod(0o755, fake)
  status, _, err = cli.call('--it-param', '-o', File.join(dir, 'x.mrb'), src, env: { 'MRBC_FALLBACK' => fake })
  check.call(status == 1 && err.include?('with --it-param there is no fallback') && !File.exist?(marker),
             "cli --it-param must not fall back: #{status} #{err}")
  status, = cli.call('-o', File.join(dir, 'x.mrb'), src, env: { 'MRBC_FALLBACK' => fake })
  check.call(status.zero? && File.exist?(marker), 'cli without --it-param falls back')
end

# bc2cpp's seam (irep.rb): mrbc_rb_image takes it_param; run_mrbc passes it only outside the byte checks.
Dir.mktmpdir('mrbc_rb_it_param_seam') do |dir|
  src = File.join(dir, 'it.rb')
  File.write(src, "[1, 2].map { it * 2 }\n")
  with, = mrbc_rb_image([src], it_param: true)
  without, = mrbc_rb_image([src])
  check.call(with.image == MrbcRb.with_options(it_param: true) { MrbcRb.compile(File.read(src), src) }, 'mrbc_rb_image it_param: true')
  check.call(without.image == MrbcRb.compile(File.read(src), src), 'mrbc_rb_image default')
  saved = ENV.to_h.slice('BC2CPP_MRBC_RB', 'BC2CPP_NO_MRBC')
  begin
    ENV['BC2CPP_NO_MRBC'] = '1'
    ENV.delete('BC2CPP_MRBC_RB')
    image = run_mrbc([src], 'it', dir, it_param: true)
    check.call(image.bytes == with.image, 'run_mrbc it_param: true in the default mode')
    check.call(run_mrbc([src], 'it', dir).bytes == without.image, 'run_mrbc default')
    # verify compares with the fork's mrbc, which compiles the call: an "mrbc" that is the emitter without --it-param
    # agrees only if the option is not applied there.
    fake = File.join(dir, 'mrbc')
    File.write(fake, "#!/bin/sh\nexec #{RbConfig.ruby.shellescape} #{File.join(__dir__, 'bin/mrbc_rb').shellescape} \"$@\"\n")
    File.chmod(0o755, fake)
    ENV.delete('BC2CPP_NO_MRBC')
    ENV['BC2CPP_MRBC_RB'] = 'verify'
    check.call(run_mrbc([src], 'it', dir, mrbc: fake, it_param: true).bytes == without.image, 'run_mrbc it_param in verify mode compiles the call')
  ensure
    %w[BC2CPP_MRBC_RB BC2CPP_NO_MRBC].each { |k| saved.key?(k) ? ENV[k] = saved[k] : ENV.delete(k) }
  end
end

puts "mrbc_rb it_param: #{checks} checks, #{failures} failures"
exit(failures.zero? ? 0 : 1)
