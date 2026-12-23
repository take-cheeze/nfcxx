#!/usr/bin/env ruby
# frozen_string_literal: true

# The closed-world prelude's TCP client sockets (tests/mrbbc/runtime/closed_world_prelude.rb, mrbbc_sock) against CRuby's: the
# program tests/mrbbc/socket/program.rb built with the prelude must print what CRuby prints, against the same loopback server.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_socket.rb
require 'open3'
require 'rbconfig'
require 'socket'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
prelude = File.join(root, 'tests/mrbbc/runtime/closed_world_prelude.rb')

server = TCPServer.new('127.0.0.1', 0)
serving = Thread.new do
  loop do
    client = server.accept
    begin
      client.write("hello\nworld\n")
      if client.wait_readable(1) && client.readpartial(100).start_with?('ping')
        client.write('abcdefgh')
        sleep 0.3
        client.wait_readable(2)
        client.readpartial(10)
        client.write('end')
      end
    rescue IOError, SystemCallError
      nil # the client has gone
    ensure
      client.close
    end
  end
end

checks = 0
Dir.mktmpdir('mrbbc-socket') do |dir|
  program = File.join(dir, 'program.rb')
  source = File.read(File.join(root, 'tests/mrbbc/socket/program.rb'))
  File.write(program, source.sub('talk(PORT)', "talk(#{server.addr[1]})"))
  expected, err, st = Open3.capture3(RbConfig.ruby, '-rsocket', program)
  raise "reference: #{err}" unless st.success?

  %w[8 4].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [prelude, program], output: File.join(dir, "socket-#{value}"), value: value)
    out, err, st = Open3.capture3(exe)
    raise "socket layout=#{value}:\n#{out}#{err}\nwant:\n#{expected}" unless st.success? && err.empty? && out == expected
    checks += 1
  end
end
serving.kill
puts "TCP sockets of the closed-world prelude: #{checks} checks passed (2 layouts)"
