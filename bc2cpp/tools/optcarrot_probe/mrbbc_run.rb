# frozen_string_literal: true

# The native route of the optcarrot world (tests/bc2cpp/run_optcarrot.sh with SCRIPT_WORLD_BACKEND=mrbbc): the bundle
# build_bundle.rb writes with OPTCARROT_NATIVE=1 (no VM shims, the mappers inlined) is the whole program, compiled by mrbbc
# (mruby bytecode -> Path B IR -> QBE -> a native executable with the libuv runtime, bc2cpp/tools/script_world/mrbbc_build.rb),
# and run headless on a ROM for some frames, as the bundle's tail does (video, audio and input :none, print_fps,
# print_video_checksum). CRuby runs the same bundle; the checksum lines must agree, and for 180 frames be the expected one.
# Prints each runtime's frames per second (optcarrot's own, over the last 10 frames: the hot path).
#   ruby mrbbc_run.rb BUNDLE ROM FRAMES CHECKSUM
#   OPTCARROT_MRBBC_EXE=path  the executable to run instead of compiling the bundle (the bundle still runs on CRuby)
require_relative '../script_world/mrbbc_build'
require 'open3'
require 'rbconfig'

bundle, rom, frames, want = ARGV
abort 'usage: mrbbc_run.rb BUNDLE ROM FRAMES CHECKSUM' unless bundle && rom && frames && want
bundle = File.expand_path(bundle)
rom = File.expand_path(rom)
root = File.expand_path('../../..', __dir__)

exe = ENV['OPTCARROT_MRBBC_EXE']
if exe.nil? || exe.empty?
  started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  exe = ScriptWorldMrbbcBuild.build(sources: [bundle], output: File.join(root, 'build/mrbbc-worlds/optcarrot/optcarrot'))
  puts format('mrbbc build to executable: %.1f s; %d bytes', Process.clock_gettime(Process::CLOCK_MONOTONIC) - started,
              File.size(exe))
end

run = lambda do |label, command|
  started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  out, err, status = Open3.capture3(*command, rom, frames, chdir: File.dirname(rom))
  seconds = Process.clock_gettime(Process::CLOCK_MONOTONIC) - started
  fps = out[/^fps: ([0-9.]+)$/, 1]
  checksum = out[/^checksum: (\d+)$/, 1]
  puts format('%s: %.2f s, exit %s, checksum=%s', label, seconds, status.exitstatus.inspect, checksum.inspect)
  puts "#{label}: hot-path #{format('%.2f', fps.to_f)} frames/s" if fps
  unless status.success?
    warn err.lines.last(5).join
    abort "FAIL #{label} exited #{status.exitstatus.inspect}"
  end
  [checksum, fps]
end

native_checksum, native_fps = run.call('mrbbc (native)', [exe])
cruby_checksum, cruby_fps = run.call('CRuby (interpreter)', [RbConfig.ruby, '--disable-gems', bundle])
abort "FAIL: mrbbc checksum #{native_checksum.inspect} != CRuby's #{cruby_checksum.inspect}" if native_checksum != cruby_checksum
abort "FAIL: checksum #{native_checksum.inspect}, want #{want}" if frames == '180' && native_checksum != want
if native_fps && cruby_fps
  puts format('mrbbc optcarrot: native %.2f fps, CRuby %.2f fps (hot path): %.2fx', native_fps.to_f, cruby_fps.to_f,
              native_fps.to_f / cruby_fps.to_f)
end
puts "PASS mrbbc optcarrot: checksum #{native_checksum}"
