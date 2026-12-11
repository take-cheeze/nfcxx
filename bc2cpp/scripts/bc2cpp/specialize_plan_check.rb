#!/usr/bin/env ruby
# frozen_string_literal: true

# Checks scripts/bc2cpp/specialize_plan.rb on a synthetic profile and type trace: self Ir summed per function (a
# call's inclusive cost is not the caller's own; compressed and namespaced names resolve), the costliest first,
# monomorphic parameters only, a statically proven one left out, optional parameters, blocks and refused methods
# skipped, --top and --min-share, and --sources (an inlined method keeps the cost of its own lines).
#
#   ruby scripts/bc2cpp/specialize_plan_check.rb

require 'fileutils'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative 'specialize_plan'

CG = <<~CG
  # callgrind format
  version: 1
  creator: nfcxx --profile-ir
  positions: line
  events: Ir
  summary: 2021
  totals: 2021

  ob=(1) /x/optcarrot
  fl=(1) /k/src/shard1.cpp
  fn=(1) Cpu_step_impl(mrb_state*, mrb_value, mrb_value, mrb_value)
  10 600
  11 200
  cfn=(2) Ppu_tick_impl(mrb_state*, mrb_value, mrb_value)
  calls=40 0
  12 9999

  fl=(2) /k/src/shard2.cpp
  fn=(2)
  20 500
  fn=(3) Rom_read_impl(mrb_state*, mrb_value, mrb_value)
  30 300
  fn=(4) Cpu_opt_impl(mrb_state*, mrb_value, mrb_value)
  40 250
  fn=(5) Apu_mix_impl(mrb_state*, mrb_value, mrb_value)
  50 120
  fn=(6) Cpu_step_impl(mrb_state*, mrb_value, mrb_value, mrb_value) [clone .part.0]
  13 20
  fn=(7) Tiny_impl(mrb_state*, mrb_value, mrb_value)
  60 1
  fn=(8) _INTERNAL_12_register_cxx_a82aaffa::Apu_mix_impl(mrb_state*, mrb_value, mrb_value)
  51 30
CG

def site(id, calls, overflow, method, impl, kind, index, name, static, scope: 'method')
  ['PARAM_SITE', 'fx', id, calls, overflow, method, impl, scope, kind, index, name, static].join("\t")
end

def klass(id, name, count) = ['PARAM_CLASS', 'fx', id, name, count].join("\t")

TRACE = [
  site(0, 50, 0, 'Cpu#step', 'Cpu_step_impl', 'req', 1, 'op', 'none:mono'), klass(0, 'Integer', 50),
  site(1, 50, 0, 'Cpu#step', 'Cpu_step_impl', 'req', 2, 'bus', 'none:mono'), klass(1, 'Bus', 50),
  # proven Integer already: nothing to assume
  site(2, 40, 0, 'Ppu#tick', 'Ppu_tick_impl', 'req', 1, 'n', 'entryfix=1'), klass(2, 'Integer', 40),
  # two classes
  site(3, 9, 0, 'Rom#read', 'Rom_read_impl', 'req', 1, 'a', 'none:mono'), klass(3, 'Integer', 5), klass(3, 'Float', 4),
  # an optional parameter: outside the first cut
  site(4, 7, 0, 'Cpu#opt', 'Cpu_opt_impl', 'opt', 1, 'x', 'none:mono'), klass(4, 'Array', 7),
  site(5, 3, 0, 'Apu#mix', 'Apu_mix_impl', 'req', 1, 'v', 'none:mono'), klass(5, 'Float', 3),
  # a block's parameter is never a plan row
  site(6, 3, 0, 'Apu#mix', 'Apu_mix_blk_impl', 'req', 1, 'w', 'none:mono', scope: 'block'), klass(6, 'Integer', 3),
  # nil has no exact test
  site(7, 2, 0, 'Tiny#t', 'Tiny_impl', 'req', 1, 'z', 'none:mono'), klass(7, 'NilClass', 2)
].join("\n") + "\n"

failures = []
check = ->(cond, what) { failures << what unless cond }

Dir.mktmpdir('specialize-plan-') do |dir|
  cg = File.join(dir, 'p.cg')
  trace = File.join(dir, 't.tsv')
  File.write(cg, CG)
  File.write(trace, TRACE)

  costs = SpecializePlan.self_ir(cg)
  check.(costs['Cpu_step_impl'] == 820, "Cpu_step_impl self Ir #{costs['Cpu_step_impl']} (want 820: 600+200+20 clone)")
  check.(costs['Ppu_tick_impl'] == 500, "Ppu_tick_impl self Ir #{costs['Ppu_tick_impl']} (want 500, by its compressed name)")

  rows, skipped, total = SpecializePlan.plan(costs, SpecializePlan.traced_methods([trace]), top: 10, min_share: 0.0)
  check.(costs['Apu_mix_impl'] == 150, "Apu_mix_impl #{costs['Apu_mix_impl']} (want 150, its internal-linkage copy included)")
  check.(total == 2021, "total #{total}")
  check.(rows.map { |r| r[:method] } == ['Cpu#step', 'Apu#mix'], "rows #{rows.map { |r| r[:method] }}")
  check.(rows.first[:params] == [%w[op Integer], %w[bus Bus]], "Cpu#step params #{rows.first[:params]}")
  why = skipped.to_h { |s| [s[:method], s[:why]] }
  check.(why['Ppu#tick'] =~ /no monomorphic/, "Ppu#tick: #{why['Ppu#tick'].inspect}")
  check.(why['Rom#read'] =~ /no monomorphic/, "Rom#read: #{why['Rom#read'].inspect}")
  check.(why['Cpu#opt'] =~ /required positionals/, "Cpu#opt: #{why['Cpu#opt'].inspect}")
  check.(why['Tiny#t'] =~ /no monomorphic/, "Tiny#t: #{why['Tiny#t'].inspect}")

  rows, = SpecializePlan.plan(costs, SpecializePlan.traced_methods([trace]), top: 1, min_share: 0.0)
  check.(rows.map { |r| r[:method] } == ['Cpu#step'], "--top 1: #{rows.map { |r| r[:method] }}")
  rows, = SpecializePlan.plan(costs, SpecializePlan.traced_methods([trace]), top: 10, min_share: 0.1)
  check.(rows.map { |r| r[:method] } == ['Cpu#step'], "--min-share 0.1: #{rows.map { |r| r[:method] }}")

  # --sources: Rom_read_impl was inlined into its caller; its body's lines (in gen.cpp) count for it, the caller's
  # own line and a helper line outside any `_impl` for the caller.
  src = File.join(dir, 'keep', 'generated')
  FileUtils.mkdir_p(src)
  File.write(File.join(src, 'gen.cpp'), <<~CPP)
    static inline mrb_value helper(mrb_value v) {
      return v;
    }
    mrb_value Rom_read_impl(mrb_state* M, mrb_value self, mrb_value a) {
      mrb_value r0 = self;
      return helper(a);
    }
    [[maybe_unused]] static mrb_value Caller_impl(mrb_state* M, mrb_value self) {
      return Rom_read_impl(M, self, self);
    }
  CPP
  inlined = File.join(dir, 'inlined.cg')
  File.write(inlined, <<~CG)
    events: Ir
    fl=(1) /tmp/x/gem/generated/gen.cpp
    fn=(1) Caller_impl(mrb_state*, mrb_value)
    9 10
    5 70
    6 30
    2 5
  CG
  ranges = SpecializePlan.impl_ranges(File.join(dir, 'keep'))
  check.(ranges['gen.cpp'] == [[4, 7, 'Rom_read_impl'], [8, 10, 'Caller_impl']], "impl_ranges #{ranges.inspect}")
  by_line = SpecializePlan.self_ir(inlined, ranges)
  check.(by_line == { 'Caller_impl' => 15, 'Rom_read_impl' => 100 }, "--sources attribution #{by_line.inspect}")
  check.(SpecializePlan.self_ir(inlined) == { 'Caller_impl' => 115 }, 'without --sources the caller has it all')

  # bc2cpp's refusal fed back: Cpu#step drops out, the next candidate stays.
  log = File.join(dir, 'bc2cpp.err')
  File.write(log, "bc2cpp: specialize: Cpu#step stays generic: has nested blocks\n")
  out, status = Open3.capture2(RbConfig.ruby, File.join(__dir__, 'specialize_plan.rb'), '--cg', cg, '--min-share', '0',
                               '--refused', log, trace)
  check.(status.success?, 'the command failed')
  plan_lines = out.lines.reject { |l| l.start_with?('#') }.map(&:strip)
  check.(plan_lines == ['Apu#mix v=Float'], "plan with --refused: #{plan_lines}")
  check.(out.include?('# skipped Cpu#step') && out.include?('refused by bc2cpp'), 'the refusal is not noted')
end

if failures.empty?
  puts 'specialize_plan_check: ok'
else
  failures.each { |f| warn "specialize_plan_check: FAIL #{f}" }
  exit 1
end
