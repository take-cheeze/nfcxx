#!/usr/bin/env ruby
# scripts/mrbbc-cx-ext.rb: a closed program with the real date, bigdecimal, digest, etc, zlib and strscan extensions (through the
# CRuby layer, unmodified C sources) prints what CRuby's own do. Also --provides and --status: the closed AR boot's native
# features, and which extension (or runtime builtin) a closed program gets each from. Needs what mrbbc_gem_layers.rb needs and
# curl (the gems are fetched from rubygems.org once; their SHA-256 is pinned).
require 'open3'
require 'tmpdir'

root = File.expand_path('../..', __dir__)
tool = File.join(root, 'scripts/mrbbc-cx-ext.rb')
app = File.join(root, 'tests/mrbbc/runtime/cruby_compat/test/closed_program/app.rb')
ruby = ENV['RUBY_CMD'] ? ENV['RUBY_CMD'].split : [RbConfig.ruby]
checks = 0
check = lambda do |ok, what|
  raise "mrbbc_cx_ext: #{what}" unless ok
  checks += 1
end

out, st = Open3.capture2e(*ruby, tool, '--provides', '/opt/ruby/lib/ruby/3.3.0/x86_64-linux/digest/sha2.so')
check.call(st.success? && out.strip == 'digest', "digest/sha2.so is digest's (#{out.strip})")
_, st = Open3.capture2e(*ruby, tool, '--provides', 'no_such_extension.so')
check.call(!st.success?, 'no_such_extension.so is provided by no extension')
list, = Open3.capture2e(*ruby, tool, '--list')
check.call(%w[date bigdecimal digest etc zlib strscan].all? { |n| list.include?("#{n}\t") }, '--list names the six extensions')

expected, _, st = Open3.capture3(RbConfig.ruby, '-W0', app) # (CRuby 3.3 warns that bigdecimal leaves the default gems)
check.call(st.success?, "the program runs under CRuby: #{expected}")
Dir.mktmpdir('mrbbc-cx-ext') do |dir|
  exe = File.join(dir, 'app')
  log, st = Open3.capture2e(*ruby, tool, '--build', 'date,bigdecimal,digest,etc,zlib,strscan', app, '-o', exe)
  check.call(st.success?, "the build: #{log[-2000..]}")
  actual, st = Open3.capture2e(exe)
  check.call(st.success? && actual == expected, "the lowered program matches CRuby:\n--- expected\n#{expected}\n--- actual\n#{actual}")
  check.call(File.size(exe) > 0, 'the executable exists')
  puts "size: #{File.size(exe)} bytes"
end
puts "mrbbc_cx_ext: #{checks} checks"
