# frozen_string_literal: true

# DOOM Ruby's render benchmark on the native route (tests/bc2cpp/run_doom.sh): the bundle build_bundle.rb writes is the whole
# program, compiled by mrbbc (bc2cpp/tools/script_world/mrbbc_build.rb) and run on a WAD for some frames, as the bundle's
# tail does. CRuby runs the same bundle; the checksum lines (of the pictures drawn) must agree.
#   ruby mrbbc_run.rb BUNDLE WAD FRAMES [WARMUP]
#   DOOM_MRBBC_EXE=path  the executable to run instead of compiling the bundle (the bundle still runs on CRuby)
#
# The renderer names methods of objects the benchmark never hands it (see build_bundle.rb), which mrbbc refuses in a closed
# program: MRBBC_LOWER_UNKNOWN_SENDS=1 has it look such a name up at run time instead (a NoMethodError, as in any Ruby).
require_relative '../script_world/mrbbc_build'
require 'open3'
require 'rbconfig'

bundle, wad, frames, warmup = ARGV
abort 'usage: mrbbc_run.rb BUNDLE WAD FRAMES [WARMUP]' unless bundle && wad && frames
bundle = File.expand_path(bundle)
wad = File.expand_path(wad)
warmup ||= '0'
root = File.expand_path('../../..', __dir__)

measure = lambda do |command|
  started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  out, err, status = Open3.capture3(*command, wad, frames, warmup)
  [Process.clock_gettime(Process::CLOCK_MONOTONIC) - started, out, err, status]
end
report = lambda do |label, (seconds, out, err, status)|
  fps = out[/^fps: ([0-9.]+)$/, 1]
  steady = out[/^steady fps: ([0-9.]+)$/, 1]
  checksum = out[/^checksum: (\d+ \d+)$/, 1]
  puts format('%s: %.2f s, exit %s, checksum=%s', label, seconds, status.exitstatus.inspect, checksum.inspect)
  puts format('%s: %.2f frames/s over %s frames, %.2f over their second half', label, fps.to_f, frames, steady.to_f) if fps
  unless status.success?
    warn err.lines.last(5).join
    abort "FAIL #{label} exited #{status.exitstatus.inspect}"
  end
  [checksum, fps]
end

exe = ENV['DOOM_MRBBC_EXE']
cruby_job = Thread.new { measure.call([RbConfig.ruby, '--disable-gems', bundle]) }
if exe.nil? || exe.empty?
  started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  ENV['MRBBC_LOWER_UNKNOWN_SENDS'] = '1'
  # (the bundle has every file of the engine it needs inlined: it has no `require` left)
  exe = ScriptWorldMrbbcBuild.build(sources: [bundle], output: File.join(root, 'build/mrbbc-worlds/doom/doom'), closed_requires: true)
  puts format('mrbbc build to executable: %.1f s; %d bytes', Process.clock_gettime(Process::CLOCK_MONOTONIC) - started,
              File.size(exe))
end
native_checksum, native_fps = report.call('mrbbc (native)', measure.call([exe]))
cruby_checksum, cruby_fps = report.call('CRuby (interpreter)', cruby_job.value)
abort 'FAIL: the native run printed no checksum' unless native_checksum
abort "FAIL: mrbbc checksum #{native_checksum.inspect} != CRuby's #{cruby_checksum.inspect}" if native_checksum != cruby_checksum
if native_fps && cruby_fps
  puts format('mrbbc doom: native %.2f fps, CRuby %.2f fps: %.2fx', native_fps.to_f, cruby_fps.to_f, native_fps.to_f / cruby_fps.to_f)
end
puts "PASS mrbbc doom: checksum #{native_checksum}"
