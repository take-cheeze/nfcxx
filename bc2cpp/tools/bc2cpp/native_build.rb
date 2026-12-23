#!/usr/bin/env ruby
# frozen_string_literal: true

# Builds bc2cpp as a self-AOT native executable through mrbbc:
# mrbc_rb + pure-Ruby Prism + Bc2cppNative (bc2cpp/tools/bc2cpp/formats.rb and native_main.rb),
# lowered by mrbbc_lower, assembled by QBE, and linked with the mrbbc runtime + libuv + Prism C parser.
require 'fileutils'
require 'optparse'
require 'tmpdir'
require_relative '../mrbc_rb/native/build'

module Bc2cppNativeBuild
  ROOT = MrbcRbNative::ROOT
  HERE = __dir__

  def self.build(output: File.join(ROOT, 'build/bc2cpp-native/bc2cpp'), keep: nil)
    Dir.mktmpdir('bc2cpp-native-entry') do |dir|
      entry = File.join(dir, 'bc2cpp_native_entry.rb')
      File.write(entry, "BC2CPP_DEFAULT_ROOT = #{ROOT.inspect}.freeze\n" +
                        %w[formats.rb native_main.rb].map { |f| File.read(File.join(HERE, f)) }.join)
      MrbcRbNative.build(output: output, keep: keep, main: entry)
    end
  end
end

if $PROGRAM_NAME == __FILE__
  output = File.join(Bc2cppNativeBuild::ROOT, 'build/bc2cpp-native/bc2cpp')
  keep = nil
  OptionParser.new do |o|
    o.banner = 'usage: native_build.rb [-o OUTPUT] [--keep DIR]'
    o.on('-o OUTPUT') { |v| output = v }
    o.on('--keep DIR') { |v| keep = v }
  end.parse!
  puts Bc2cppNativeBuild.build(output: output, keep: keep)
end
