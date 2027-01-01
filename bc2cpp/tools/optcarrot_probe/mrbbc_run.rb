# frozen_string_literal: true

# The native route of the optcarrot world (tests/bc2cpp/run_optcarrot.sh with SCRIPT_WORLD_BACKEND=mrbbc): the bundle
# build_bundle.rb writes with OPTCARROT_NATIVE=1 (no VM shims, the mappers inlined) is the whole program, compiled by mrbbc
# (mruby bytecode -> Path B IR -> QBE -> a native executable with the libuv runtime, bc2cpp/tools/script_world/mrbbc_build.rb),
# and run headless on a ROM for some frames, as the bundle's tail does (video, audio and input :none, print_fps,
# print_video_checksum). CRuby runs the same bundle; the checksum lines must agree, and for 180 frames be the expected one.
# Prints each runtime's frames per second (optcarrot's own, over the last 10 frames: the hot path).
#   ruby mrbbc_run.rb BUNDLE ROM FRAMES CHECKSUM
#   OPTCARROT_MRBBC_EXE=path  the executable to run instead of compiling the bundle (the bundle still runs on CRuby)
#   OPTCARROT_MRBBC_IMAGE=0   leave out the world image check (on by default when the bundle is compiled here)
#
# The world image (docs/notes/mrbbc-world-image.md): the boot (the class bodies and Optcarrot::NES.new, which reads the ROM and
# builds the emulator's tables) runs once in nfcast-rb, until Optcarrot::NES#run starts, and its world is linked into a second
# executable built from the image's IR (scripts/mrbbc-world-image.rb --ir, --embed). That executable starts at NES#run: its
# checksum must be the booted one's. The image holds the ROM and the frame count it was taken with. A second image, of one
# frame, times the start: the same executable booting (MRBBC_WORLD_RESTORE=0) against restoring it (best of 3).
require_relative '../script_world/mrbbc_build'
require 'digest'
require 'open3'
require 'rbconfig'

bundle, rom, frames, want = ARGV
abort 'usage: mrbbc_run.rb BUNDLE ROM FRAMES CHECKSUM' unless bundle && rom && frames && want
bundle = File.expand_path(bundle)
rom = File.expand_path(rom)
root = File.expand_path('../../..', __dir__)

exe = ENV['OPTCARROT_MRBBC_EXE']
image = ENV['OPTCARROT_MRBBC_IMAGE'] != '0' && (exe.nil? || exe.empty?)

# The world image of the boot up to NES#run with ROM and COUNT frames: IMAGE, and IR, the IR it was taken from (EMBED: the image
# as C). Returns the seconds it took.
take_image = lambda do |image_path, ir, count, embed = nil|
  started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  command = [RbConfig.ruby, File.join(root, 'scripts/mrbbc-world-image.rb'), bundle, '-o', image_path,
             '--entry', 'Optcarrot::NES#run', '--ir', ir, *(embed ? ['--embed', embed] : []), '--', rom, count]
  out, status = Open3.capture2e(*command)
  abort "#{out.lines.last(10).join}FAIL mrbbc optcarrot: the world image at NES#run (#{count} frames) failed" unless status.success?
  Process.clock_gettime(Process::CLOCK_MONOTONIC) - started
end

# Nothing of the image's side needs the booted executable or the CRuby run: it is taken and built in a thread while the
# booted program is built and CRuby runs the bundle (another), and its results are printed where they were before.
if image
  dir = File.join(root, 'build/mrbbc-worlds/optcarrot')
  img, ir, c = %w[optcarrot.img optcarrot-image.ir optcarrot-image.c].map { |f| File.join(dir, f) }
  one, one_ir = %w[optcarrot-1.img optcarrot-1.ir].map { |f| File.join(dir, f) }
  image_job = Thread.new do
    Thread.current.report_on_exception = false
    take_seconds = take_image.call(img, ir, frames, c)
    started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    image_exe = ScriptWorldMrbbcBuild.build(sources: [], output: File.join(dir, 'optcarrot-image'), ir: ir, extra_c: [c])
    build_seconds = Process.clock_gettime(Process::CLOCK_MONOTONIC) - started
    take_image.call(one, one_ir, '1')
    [take_seconds, image_exe, build_seconds]
  end
end
measure = lambda do |command, env = {}, count = frames|
  started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  out, err, status = Open3.capture3(env, *command, rom, count, chdir: File.dirname(rom))
  [Process.clock_gettime(Process::CLOCK_MONOTONIC) - started, out, err, status]
end
report = lambda do |label, (seconds, out, err, status)|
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
run = ->(label, command, env = {}, count = frames) { report.call(label, measure.call(command, env, count)) }

cruby_job = Thread.new { measure.call([RbConfig.ruby, '--disable-gems', bundle]) }
if exe.nil? || exe.empty?
  started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  # (the native bundle has every file of optcarrot inlined; its `require "zlib"` and `require "stackprof"` name none of them)
  exe = ScriptWorldMrbbcBuild.build(sources: [bundle], output: File.join(root, 'build/mrbbc-worlds/optcarrot/optcarrot'),
                                    closed_requires: true)
  puts format('mrbbc build to executable: %.1f s; %d bytes', Process.clock_gettime(Process::CLOCK_MONOTONIC) - started,
              File.size(exe))
end

native_checksum, native_fps = run.call('mrbbc (native)', [exe])
cruby_checksum, cruby_fps = report.call('CRuby (interpreter)', cruby_job.value)
abort "FAIL: mrbbc checksum #{native_checksum.inspect} != CRuby's #{cruby_checksum.inspect}" if native_checksum != cruby_checksum
abort "FAIL: checksum #{native_checksum.inspect}, want #{want}" if frames == '180' && native_checksum != want
if native_fps && cruby_fps
  puts format('mrbbc optcarrot: native %.2f fps, CRuby %.2f fps (hot path): %.2fx', native_fps.to_f, cruby_fps.to_f,
              native_fps.to_f / cruby_fps.to_f)
end

if image
  seconds, image_exe, build_seconds = image_job.value
  puts format('world image at Optcarrot::NES#run: %.1f s to take; %d bytes', seconds, File.size(img))
  puts format('mrbbc build with the image linked: %.1f s; %d bytes', build_seconds, File.size(image_exe))
  # the image records its IR's digest; the restore checks it when asked
  image_checksum, = run.call('mrbbc (from the world image)', [image_exe],
                             { 'MRBBC_WORLD_RESTORE_PROGRAM' => Digest::SHA256.hexdigest(File.read(ir)) })
  abort "FAIL: the world image's checksum #{image_checksum.inspect} != the booted #{native_checksum.inspect}" if image_checksum != native_checksum

  # the start: one frame, booted by the same executable against restored from a one-frame image of the same program
  same = ->(path) { File.read(path).lines.drop(1) } # the first line names the work file the IR was lowered from
  abort 'FAIL: the one-frame image was taken from another IR' unless same.call(one_ir) == same.call(ir)
  best = lambda do |env|
    Array.new(3) do
      started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
      out, err, status = Open3.capture3(env, image_exe, rom, '1', chdir: File.dirname(rom))
      abort "#{err}FAIL: one frame (#{env}) exited #{status.exitstatus.inspect}" unless status.success?
      [Process.clock_gettime(Process::CLOCK_MONOTONIC) - started, out[/^checksum: (\d+)$/, 1]]
    end.min_by(&:first)
  end
  boot_time, boot_sum = best.call('MRBBC_WORLD_RESTORE' => '0')
  restore_time, restore_sum = best.call('MRBBC_WORLD_RESTORE' => one)
  abort "FAIL: one frame booted gives checksum #{boot_sum.inspect}, restored #{restore_sum.inspect}" if boot_sum != restore_sum
  puts format('mrbbc optcarrot start (one frame, best of 3): booted %.0f ms, from the world image %.0f ms (%d bytes)',
              boot_time * 1000, restore_time * 1000, File.size(one))
end
puts "PASS mrbbc optcarrot: checksum #{native_checksum}#{image ? ', and from the world image' : ''}"
