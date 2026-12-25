#!/usr/bin/env ruby
# End-to-end state-record CLI migration. --compare-cpp also builds the same class with bc2cpp's C++ backend.
require 'digest'
require 'open3'
require 'rbconfig'
require 'tmpdir'

compare_cpp = ARGV.delete('--compare-cpp')
abort 'usage: mrbbc_scripts.rb [--compare-cpp]' unless ARGV.empty?
root = File.expand_path('../..', __dir__)
ruby = RbConfig.ruby
reference = [ruby, File.join(root, 'scripts/nfcxx-state-records.rb')]
sep = "\x1e"
cases = [[], [sep, sep], ['only'], ['only', sep], ['tmp', 'a', sep, 'tmp', sep],
         ['root', '/r/x y', sep, 'tmp', '', sep, 'inputs', 'a.cu', 'b.cu', sep, 'literal', '$HOME=1'],
         ['', '', sep, "line\nbreak", "\xff\xfe".b, sep, 'trailing'],
         ['many', *Array.new(512) { |i| "value #{i}\n" }, sep]]
checks = 0
check = lambda do |label, condition|
  raise label unless condition
  checks += 1
end
run = lambda do |command, args|
  out, err, status = Open3.capture3(*command, *args)
  [out.b, err.b, status.exitstatus]
end
expected = cases.map { |args| run.call(reference, args) }
clock = -> { Process.clock_gettime(Process::CLOCK_MONOTONIC) }
measurements = []
benchmark = lambda do |name, command, build_time|
  # Includes process startup, representative of the driver's small helper invocations.
  args = cases[5]
  start = clock.call
  20.times { check.call("#{name}: timed output mismatch", run.call(command, args) == expected[5]) }
  measurements << [name, build_time, (clock.call - start) * 1000 / 20, File.size(command.last)]
end

Dir.mktmpdir('mrbbc-scripts') do |dir|
  [%w[8 stress], %w[4 stress], %w[16 stress], %w[8 release]].each do |value, mode|
    output = File.join(dir, "value-#{value}-#{mode}")
    start = clock.call
    out, err, status = Open3.capture3({ 'MRBBC_VALUE' => value, 'RT_CFLAGS' => '' },
                                    ruby, File.join(root, 'scripts/setup-mrbbc-scripts.rb'), output)
    check.call("build value=#{value}: #{err}", status.success?)
    build_time = clock.call - start
    exe = File.join(output, 'nfcxx-state-records')
    command = [{ 'MRBBC_GC_THRESHOLD' => mode == 'stress' ? '1' : nil }, exe]
    check.call('setup must print the installed path', out == "#{exe}\n")
    cases.each_with_index do |args, i|
      check.call("mrbbc value=#{value}, case #{i}", run.call(command, args) == expected[i])
    end
    before = Digest::SHA256.file(exe).hexdigest
    _, _, failed = Open3.capture3({ 'NFCXX_PATHB_CODEGEN' => 'qbe', 'QBE' => File.join(dir, 'missing-qbe') }, ruby,
                                  File.join(root, 'scripts/setup-mrbbc-scripts.rb'), output)
    check.call('failed rebuild changed installed executable', !failed.success? && Digest::SHA256.file(exe).hexdigest == before)
    benchmark.call("mrbbc/#{value} (#{mode})", command, build_time)
  end

  if compare_cpp
    require_relative '../../bc2cpp/scripts/bc2cpp/fixture_runtime'
    require_relative '../../bc2cpp/tools/bc2cpp/irep'
    runtime = Bc2cppFixtureRuntime
    library = runtime.full
    abort '--compare-cpp requires BC2CPP_WORLD_ROOT and BC2CPP_MRUBY_FULL (a prebuilt fork runtime)' unless library
    ENV['BC2CPP_SIG_DIRS'] = ''
    cppdir = File.join(dir, 'cpp')
    Dir.mkdir(cppdir)
    start = clock.call
    code, diagnostics = runtime.generate(File.read(File.join(root, 'scripts/nfcxx-state.rb')), cppdir,
                                         only_owners: ['NfcxxState'], skip_unsupported: false)
    check.call('bc2cpp emitted an unsupported method', !code.include?('#error'))
    registrations = runtime.registrations(diagnostics, ['NfcxxState'])
    check.call('bc2cpp must compile all five state methods', registrations.size == 5)
    run_mrbc([File.join(root, 'scripts/nfcxx-state-records-main.rb')], 'cli', cppdir)
    arrays = %w[fixture cli].map do |name|
      "static const uint8_t #{name}[] = {#{File.binread(File.join(cppdir, "#{name}.mrb")).bytes.join(',')}};"
    end.join("\n")
    main = File.join(cppdir, 'main.cpp')
    File.write(main, <<~CPP)
      #include "fixture_gen.cpp"
      #include <mruby/irep.h>
      #include <mruby/array.h>
      #include <mruby/string.h>
      #include <mruby/variable.h>
      #include <cstring>
      #{arrays}
      int main(int argc, char **argv) {
        mrb_state *M = mrb_open();
        if (!M) return 1;
        mrb_load_irep_buf(M, fixture, sizeof(fixture));
        if (M->exc) { mrb_print_error(M); mrb_close(M); return 1; }
        bc2cpp_gem_init(M);
        bc2cpp_set_instance_tts(M);
        #{registrations.join("\n")}
        mrb_value args = mrb_ary_new(M);
        for (int i = 1; i < argc; ++i)
          mrb_ary_push(M, args, mrb_str_new(M, argv[i], std::strlen(argv[i])));
        mrb_const_set(M, mrb_obj_value(M->object_class), mrb_intern_lit(M, "ARGV"), args);
        mrb_load_irep_buf(M, cli, sizeof(cli));
        int rc = M->exc ? 1 : 0;
        if (rc) mrb_print_error(M);
        mrb_close(M);
        return rc;
      }
    CPP
    exe = File.join(cppdir, 'state-records')
    _, err, status = Bc2cppCxx.capture3('-std=c++17', '-O2', '-w', *runtime.library_defines(library),
                                      "-I#{library}/include", "-I#{BC2CPP_WORLD_ROOT}/mruby-rgss/src",
                                      "-I#{BC2CPP_WORLD_ROOT}/include", main, "#{library}/lib/libmruby.a",
                                      *runtime.library_libraries(library), '-o', exe)
    check.call("bc2cpp link: #{err}", status.success?)
    build_time = clock.call - start
    cases.each_with_index { |args, i| check.call("bc2cpp case #{i}", run.call([exe], args) == expected[i]) }
    benchmark.call('bc2cpp C++ + mruby CLI', [exe], build_time)
  end
  benchmark.call('CRuby', reference, 0)
end
puts "state-records: #{checks} checks passed"
puts 'backend | build seconds | mean CLI milliseconds (20 runs) | executable/source bytes'
measurements.each { |name, build, ms, bytes| puts format('%s | %.3f | %.3f | %d', name, build, ms, bytes) }
