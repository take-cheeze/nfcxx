#!/usr/bin/env ruby
# frozen_string_literal: true

# A host layer of the caller's own (MRBBC_HOST_BACKEND, mrbrt_uv.h), without libuv: a backend with one file in memory over
# mrbrt_host_default.c, and the POSIX backend.
require 'open3'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

BACKEND = <<~C
  #include "mrbrt_uv.h"
  #include <string.h>
  static const char rom[] = "from flash";
  static size_t at;
  int mrbbc_uv_open(const char *path, int writing) { at = 0; return !writing && strcmp(path, "rom:hello") == 0 ? 100 : -2; }
  long mrbbc_uv_read(int fd, char *data, unsigned int size) {
    size_t n = sizeof rom - 1 - at;
    if (fd != 100) return -9;
    if (n > size) n = size;
    memcpy(data, rom + at, n);
    at += n;
    return (long)n;
  }
  int mrbbc_uv_close(int fd) { return fd == 100 ? 0 : -9; }
C

def run(dir, name, backend, source)
  script = File.join(dir, "#{name}.rb")
  File.write(script, source)
  ENV['MRBBC_HOST_BACKEND'] = backend
  exe = File.join(dir, name)
  ScriptWorldMrbbcBuild.build(sources: [script], output: exe)
  out, status = Open3.capture2e(exe, chdir: dir)
  abort "#{name}: #{status}: #{out}" unless status.success?
  out
end

def check(name, got, want) = got == want || abort("#{name}: got #{got.inspect}, want #{want.inspect}")

Dir.mktmpdir('mrbbc-host') do |dir|
  own = File.join(dir, 'rom_backend.c')
  File.write(own, BACKEND)
  check('own backend', run(dir, 'own', own, <<~RUBY), "from flash\nENOENT\nENOSYS\n0\n")
    puts File.read("rom:hello")
    begin
      File.read("nowhere")
    rescue Errno::ENOENT
      puts "ENOENT"
    end
    begin
      File.delete("rom:hello")
    rescue Errno::ENOSYS
      puts "ENOSYS"
    end
    puts ENV.to_h.size
  RUBY
  check('posix backend', run(dir, 'posix', 'posix', <<~RUBY), "kept\ntrue\ntrue\nchild\n")
    File.write("f", "kept")
    File.symlink("f", "link")
    puts File.read("link")
    made = Dir.mktmpdir("x")
    puts File.directory?(made)
    puts made.include?("/x")
    Dir.rmdir(made)
    exec "/bin/echo", "child"
  RUBY
end
puts 'mrbbc host backend: ok'
