# frozen_string_literal: true

# Compile the sources to a RITE binary and build the whole Irep tree from it.
#
# The compiler is the Ruby emitter (bc2cpp/tools/mrbc_rb); the fork's `mrbc` is an optional fallback and oracle:
#   MRBC=<mrbc>            the fallback for an input the emitter does not cover (a caller may pass it explicitly, e.g.
#                          mrbgem.rake passes `spec.build.mrbcfile`: the right mrbc depends on which build invokes this);
#                          unset, `mrbc` on PATH is used if there is one
#   no mrbc at all         the emitter serves every input; one it does not cover aborts naming the files and the reason
#   BC2CPP_NO_MRBC=1       never run an mrbc, even if MRBC is set or one is on PATH (same as having none)
#   BC2CPP_MRBC_RB=0       always mrbc;  =verify  emitter and mrbc must agree byte for byte (needs an mrbc);
#                          =snapshot  the emitter's bytes must match the recorded hash of mrbc's output (no mrbc; see below)
#   BC2CPP_MRBC_RB_LOG=f   one line per compile naming who served it
require_relative 'insn_operands'
require_relative 'insn_decoder'
require_relative 'irep_scans'
require_relative 'irep_cache'
require_relative 'class_scope'
require_relative 'bytecode_ir'
require_relative 'bytecode_ir_containers'

MRBC = ENV['MRBC'].to_s.empty? ? 'mrbc' : ENV['MRBC']

# The Struct-style surface of a record class: the members named by its MEMBERS constant, construction from one Hash of
# them, [] / []=, members, to_h, and ==, eql?, hash and inspect over the members. A record keeps ivars beyond its members
# (cached or deferred state), which mruby does not allow on a Struct instance, so the record classes are plain classes.
module MemberRecord
  def initialize(fields = {})
    unknown = fields.keys - self.class::MEMBERS
    raise ArgumentError, "bc2cpp: unknown #{self.class} member #{unknown.first.inspect}" unless unknown.empty?

    self.class::MEMBERS.each { |key| public_send(:"#{key}=", fields[key]) }
  end

  def [](key)
    raise NameError, "bc2cpp: no #{self.class} member #{key.inspect}" unless self.class::MEMBERS.include?(key)

    public_send(key)
  end

  def []=(key, value)
    raise NameError, "bc2cpp: no #{self.class} member #{key.inspect}" unless self.class::MEMBERS.include?(key)

    public_send(:"#{key}=", value)
  end

  def members = self.class::MEMBERS

  def to_h = members.to_h { |key| [key, self[key]] }

  def ==(other)
    other.instance_of?(self.class) && members.all? { |key| self[key] == other[key] }
  end

  def eql?(other)
    other.instance_of?(self.class) && members.all? { |key| self[key].eql?(other[key]) }
  end

  # Equal records (eql?) have equal members, so a hash over the leading ones is consistent with eql?. Hashing every member
  # walked an Irep's instructions, pool and child ireps on each Hash or Set lookup, which dominated bc2cpp run as an
  # mruby executable (docs/bc2cpp-self-compile.md).
  def hash = [self.class, *members.first(3).map { |key| self[key] }].hash

  def inspect
    "#<#{self.class} #{members.map { |key| "#{key}=#{self[key].inspect}" }.join(', ')}>"
  end
end

class Irep
  include MemberRecord
  include IrepScans

  MEMBERS = %i[label nlocals nregs pool syms reps lv instructions file catch_handlers].freeze

  # Spelled out, not attr_accessor(*MEMBERS): bc2cpp's registry refuses an attr_* call whose names are not literal, and
  # bc2cpp compiles its own sources (docs/bc2cpp-self-compile.md).
  attr_accessor :label, :nlocals, :nregs, :pool, :syms, :reps, :lv, :instructions, :file, :catch_handlers

  # A digest of the irep's own code (its locals, registers, pool, symbols and instructions), not its label or its
  # children. mrbc compiles one method to the same code in every compile unit, so (digest, send address) names one
  # bytecode send in the closed-list proof and in the generated code alike; labels are per compile.
  def content_digest
    @content_digest ||= begin
      require 'digest'
      code = [nlocals, nregs, pool, syms, instructions.map { |i| [i.op, i.args, i.raw] }]
      Digest::SHA256.hexdigest(code.inspect)[0, 16]
    end
  end

  # label => Irep of the whole tree this irep belongs to (set by load_ireps);
  # an ivar, not a member, so Struct#==/hash/inspect never walk the cycle.
  attr_accessor :tree

  # The emitter's class-scope record of this irep (see class_scope.rb), nil when the tree came from mrbc. An ivar, not a member.
  attr_accessor :class_scope

  # Instruction whose address is +addr+, as an index into #instructions.
  def index_of_addr(addr)
    BytecodeIR.for(self).address_to_index[addr]
  end

  # Yields `(insn, index)` for each instruction whose op is one of +ops+, in program order.
  def each_with_op(*ops, &block)
    BytecodeIR.for(self).each_with_op_in(ops, &block)
  end

  # The ENTER instruction (nil for a bodyless zero-argument method).
  def enter
    return @enter if defined?(@enter)

    @enter = BytecodeIR.for(self).instructions_with_op(:ENTER).first
  end

  def enter_index
    return @enter_index if defined?(@enter_index)

    @enter_index = nil
    each_with_op(:ENTER) do |_insn, index|
      @enter_index = index
      break
    end
    @enter_index
  end

  # mrbc -v prints EXT1/EXT2/EXT3 as their own lines widening the next
  # instruction; this is the index of the nearest real opcode at or before
  # +from+, or -1.
  EXT_OPS = BytecodeIR::Ops::EXT

  def previous_real_index(from)
    index = from
    index -= 1 while index >= 0 && EXT_OPS.include?(BytecodeIR.for(self).source_at(index)&.op)
    index
  end

  # Nearest instruction at or before index +from+ whose first register operand
  # is +reg+ (digits), i.e. the write a register read at from + 1 sees.
  def last_writer(from, reg)
    index = last_writer_index(from, reg)
    index && BytecodeIR.for(self).source_at(index)
  end

  def last_writer_index(from, reg)
    BytecodeIR.for(self).last_writer_index(from, reg)
  end

  # The first non-MOVE instruction writing +reg+ at or before index +from+,
  # following MOVE copies to their source register (BytecodeIR::Program#copy_root).
  # Nil when the register is never written or a MOVE has no source.
  def source_writer(from, reg)
    BytecodeIR.for(self).copy_root(from, reg)&.writer
  end

  # Instructions whose address lies in +range+ (`b...e`, `(t + 1)..`).
  def instructions_at(range)
    instructions.select { |insn| range.cover?(insn.addr) }
  end
end
# One decoded instruction. `args` is the disassembly's operand text, kept only
# for diagnostics and comments; every pass reads the typed operands through
# InsnOperands (see OperandSchema).
# One decoded instruction (Symbol +op+). A plain class rather than a Struct: under mruby a Struct instance cannot hold
# instance variables, and the typed operands and deferred disassembly live in ivars. The members keep the Struct's
# names and its [] / []= / to_h / members / == surface.
class Insn
  include InsnOperands
  include MemberRecord

  MEMBERS = %i[lineno addr op args raw frozen_literal].freeze

  attr_accessor :lineno, :addr, :frozen_literal

  # Hand-built test insns pass String ops; normalize to Symbol so every
  # consumer sees one type. Decoded insns already carry Symbols.
  def op=(name)
    @op = name.is_a?(String) ? name.intern : name
  end

  attr_reader :op

  # A decoded instruction (Symbol +op+). Built through the constructor: under mruby, allocate leaves a Struct without its
  # members, so the fields are set by initialize.
  # Sets the fields directly: MemberRecord's keyword initialize costs a Hash and six reflective setter calls (with an
  # interned name each) per instruction, which dominated decoding under mruby (about 3x slower, ~30% more memory per Insn).
  def self.decoded(lineno, addr, op, frozen_literal)
    insn = allocate
    insn.send(:init_decoded, lineno, addr, op, frozen_literal)
    insn
  end

  # The same state MemberRecord#initialize(lineno:, addr:, op:, frozen_literal:) leaves: args and raw are nil until
  # defer_disassembly / materialize_disassembly fill them.
  def init_decoded(lineno, addr, op, frozen_literal)
    @lineno = lineno
    @addr = addr
    @op = op.is_a?(String) ? op.intern : op
    @frozen_literal = frozen_literal
    @args = nil
    @raw = nil
  end
  private :init_decoded

  def defer_disassembly(decoder, name, values, next_pc)
    @disassembly_decoder = decoder
    @disassembly_name = name
    @disassembly_values = values
    @disassembly_next_pc = next_pc
  end

  def args
    materialize_disassembly
    @args
  end

  def raw
    materialize_disassembly
    @raw
  end

  def args=(text)
    materialize_disassembly
    @args = text
  end

  def raw=(text)
    materialize_disassembly
    @raw = text
  end

  def freeze
    materialize_disassembly
    super
  end

  private

  def materialize_disassembly
    return unless @disassembly_decoder

    @args, @raw = @disassembly_decoder.disassembly(self, @disassembly_name, @disassembly_values, @disassembly_next_pc)
    @disassembly_decoder = @disassembly_name = @disassembly_values = @disassembly_next_pc = nil
  end

  public

  # An Insn for code the compiler synthesizes (no disassembly line behind it).
  def self.synthetic(op, args)
    new(lineno: 0, addr: 0, op: op, args: args, raw: "#{op} #{args}")
  end
end
# One entry of an irep's catch handler table (mruby/irep.h
# `struct mrb_irep_catch_handler`) from the RITE binary. `type` is :rescue or
# :ensure; the addresses are Insn#addr byte offsets.
CatchHandler = Struct.new(:type, :begin_addr, :end_addr, :target, keyword_init: true)
# `kind`: nil for ordinary defs and most synthetic (irep: nil) entries. Set to
# :ivar_accessor only where the native body is known to be a plain
# attr_reader/writer (see build_registry), which lets IVAR_ACCESSOR_DEVIRT
# inline mrb_iv_get/mrb_iv_set. Other synthetic defs (Struct members, which are
# not ivars; module_function copies; NATIVE_SRCS names) must stay untagged:
# tagging them would be a silent wrong-value bug, not a missed optimization.
# `core`: the body comes from mruby's own Ruby (CoreDefs, set by the driver).
# `installer`: :define_method_def for a `define_method(:x) { }` body (DefineMethodSites), :alias for an alias, else
# nil. The tag is not spelled :define_method: a Symbol that names an installer is a value the installed-name scans
# must prove is never sent (closed_world.rb symbol_load_proven?), and a tag stored in every MethodDef could not be.
# `site`: for an accessor a loop installs (LoopInstallers), the [irep label, index] of each attr_* send
# of that loop, else nil.
MethodDef = Struct.new(:name, :owner, :irep, :visibility, :kind, :copy_irep, :copy_owner, :core, :installer, :site,
                       keyword_init: true)

# ---------------------------------------------------------------------------
# mrbc compiles several files on one command line as one program (with class
# reopening across files), which is what makes a whole-gem closed world
# possible. The RITE binary (`-g`) carries everything bc2cpp needs: the irep
# tree, iseq bytes, pool, symbols, local-variable names, file and catch table.
# ---------------------------------------------------------------------------
#
# `rites` is optional: the irep tree as RiteBinary::RiteIrep records in depth-first pre-order (what RiteBinary.parse(bytes)
# returns). The emitter hands it over (MrbcRb::Result#ireps) so decode_ireps need not parse the image it just serialized;
# an image from mrbc (or read from a file) has none and is parsed.
# +annotations+: the emitter's class-scope table (MrbcRb::Annotations), nil for an mrbc-compiled image.
RiteImage = Struct.new(:bytes, :rites, :annotations)

# The `mrbc` binary is optional. +mrbc+ is the command (MRBC from the environment, else `mrbc` on PATH); it counts only
# when it names an executable file, so with MRBC unset and no `mrbc` on PATH there is no fallback and the emitter must
# serve every input (an input it does not cover aborts the run, naming the files and the reason).
def mrbc_command(mrbc)
  return nil if ENV['BC2CPP_NO_MRBC'].to_s == '1' || mrbc.nil? || mrbc.to_s.empty?
  return (File.file?(mrbc) && File.executable?(mrbc) ? mrbc : nil) if mrbc.to_s.include?(File::SEPARATOR)

  ENV.fetch('PATH', '').split(File::PATH_SEPARATOR).map { |dir| File.join(dir, mrbc) }
     .find { |path| File.file?(path) && File.executable?(path) }
end

# +it_param+: the emitter compiles CRuby 3.4's implicit block parameter `it` (MrbcRb.it_param) instead of the fork's method
# call; the mrbbc backend (backend.rb), which compiles CRuby programs, asks for it. Only in the default mode: verify and
# snapshot compare with what the fork's mrbc writes, and the mrbc fallback compiles the call.
# +embedded_vars+: likewise for brace-less interpolation, `"#@ivar"`, `"#@@cvar"`, `"#$gvar"` (MrbcRb.embedded_vars; mruby 4.1
# and CRuby interpolate the variable, the fork's parser reads the characters).
# +mruby41+: all of mruby 4.1's language the emitter covers (`mrbc_rb --mruby41`): it_param, embedded_vars and 4.1's codegen
# fixes (MrbcRb.options[:mruby41]).
def run_mrbc(src_paths, symbol, out_dir, mrbc: MRBC, emitter: true, it_param: false, embedded_vars: false, mruby41: false)
  mrb_path = File.join(out_dir, "#{symbol}.mrb")
  paths = Array(src_paths)
  mrbc = mrbc_command(mrbc)
  # The Ruby emitter (bc2cpp/tools/mrbc_rb) compiles the source files it covers without mrbc (several files as the one program
  # mrbc makes of them); any other input, or a construct the emitter does not cover yet, goes to mrbc when there is one. It is
  # the default:
  #   BC2CPP_MRBC_RB=0       always mrbc (aborts when there is none)
  #   BC2CPP_MRBC_RB=verify  emitter and mrbc both compile every input and the bytes must be identical (CI uses this);
  #                          BC2CPP_MRBC_SNAPSHOT_RECORD=<file> appends "<key> <mrbc's value>" per input, for snapshot.rb --update
  #   BC2CPP_MRBC_RB=snapshot  no mrbc needed: the emitter's bytes must hash to what mrbc once wrote for the same sources
  #                          (bc2cpp/tools/mrbc_rb/snapshot.txt); an input not in it aborts, see mrbc_rb/snapshot.rb
  mode = ENV.fetch('BC2CPP_MRBC_RB', '')
  reason = 'disabled'
  analysis_only = !emitter && mrbc && mode != 'verify'
  reason = 'analysis-only input' if analysis_only
  unless mode == '0' || analysis_only
    additions = !%w[verify snapshot].include?(mode)
    result, reason = mrbc_rb_image(paths, it_param: (it_param || mruby41) && additions,
                                          embedded_vars: (embedded_vars || mruby41) && additions, mruby41: mruby41 && additions)
    if result
      image = result.image
      if mode == 'verify'
        abort 'mrbc_rb: BC2CPP_MRBC_RB=verify needs an mrbc (set MRBC)' unless mrbc
        system(mrbc, '-g', '-o', mrb_path, *paths, exception: true)
        expected = File.binread(mrb_path)
        abort "mrbc_rb: bytes differ from mrbc for #{symbol} (#{paths.size} input(s): #{paths.first}...)" unless expected == image
        if (record = ENV['BC2CPP_MRBC_SNAPSHOT_RECORD']) && !record.empty?
          require_relative '../mrbc_rb/snapshot'
          MrbcRb::Snapshot.record(paths.map { |path| [File.binread(path), path] }, expected, record)
        end
      elsif mode == 'snapshot'
        require_relative '../mrbc_rb/snapshot'
        begin
          verdict = MrbcRb::Snapshot.check(paths.map { |path| [File.binread(path), path] }, image)
        rescue MrbcRb::Snapshot::NotInSnapshot => e
          abort "mrbc_rb: #{e.message}"
        end
        abort "mrbc_rb: bytes differ from the snapshot of mrbc's output for #{symbol} (#{paths.size} input(s): #{paths.first}...)" unless verdict == :ok
      end
      mrbc_rb_log(paths.size, 'emitter', '-', symbol)
      File.binwrite(mrb_path, image)
      return RiteImage.new(image, rites_from_tree(result.tree), result.annotations)
    end
  end
  unless mrbc
    mrbc_rb_log(paths.size, 'none', reason, symbol)
    abort "bc2cpp: the Ruby emitter (mrbc_rb) cannot compile #{paths.size > 1 ? "#{paths.size} files" : 'the file'} for #{symbol} " \
          "and no mrbc is available (MRBC is unset or not executable, and none is on PATH): #{reason}\n" \
          "  files: #{paths.first(5).join(' ')}#{paths.size > 5 ? " ... (#{paths.size} in all)" : ''}\n" \
          '  Set MRBC=<fork mrbc> to compile what the emitter does not cover with it, or extend bc2cpp/tools/mrbc_rb.'
  end
  mrbc_rb_log(paths.size, 'mrbc', reason, symbol)
  system(mrbc, '-g', '-o', mrb_path, *paths, exception: true)
  RiteImage.new(File.binread(mrb_path))
end

# BC2CPP_MRBC_RB_LOG=<file>: one line per run_mrbc call: "<inputs>\t<emitter|mrbc>\t<reason>\t<symbol>", where reason is
# disabled or Unsupported(<message>) for an mrbc run, and "-" for the emitter.
def mrbc_rb_log(count, served_by, reason, symbol)
  log = ENV['BC2CPP_MRBC_RB_LOG']
  return if log.nil? || log.empty?

  File.open(log, 'a') { |f| f.write("#{count}\t#{served_by}\t#{reason.to_s.tr("\n\t", '  ')}\t#{symbol}\n") }
end

# [the RITE binary of the source files +paths+ from the Ruby emitter (a MrbcRb::Result: binary plus irep tree), nil]
# or [nil, "Unsupported(message)"] when it does not cover them.
# +it_param+, +embedded_vars+, +mruby41+: see run_mrbc.
def mrbc_rb_image(paths, it_param: false, embedded_vars: false, mruby41: false)
  require_relative '../mrbc_rb/mrbc_rb'
  require_relative '../mrbc_rb/file_part'
  source = mruby41 ? MrbcRb::FilePart.method(:read) : ->(path) { [File.binread(path), path] }
  image = MrbcRb.with_options(**MrbcRb.options, it_param: it_param, embedded_vars: embedded_vars, mruby41: mruby41) do
    if paths.size == 1
      MrbcRb.compile_result(*source.call(paths.first))
    else
      MrbcRb.compile_files_result(mruby41 ? MrbcRb::FilePart.read_all(paths) : paths.map { |path| source.call(path) })
    end
  end
  [image, nil]
rescue MrbcRb::Error => e
  # Unsupported, or a source Prism rejects (mrbc then reports the syntax error itself).
  [nil, "#{e.class.name.split('::').last}(#{e.message})"]
rescue StandardError => e
  # An emitter bug must not break a build that mrbc can serve; BC2CPP_MRBC_RB=verify (CI) still fails loudly.
  raise if ENV['BC2CPP_MRBC_RB'] == 'verify'

  [nil, "Crash(#{e.class}: #{e.message[0, 100]})"]
end

# The irep tree of MrbcRb::Result (MrbcRb::RiteDump::Irep, nested) as the flat depth-first RiteBinary::RiteIrep records
# RiteBinary.parse reads from the same image: the catch table is split off the iseq tail, the bigint's length byte dropped, and
# a DBG section (always there: -g) / LVAR section (when some irep has locals) is as RiteBinary.parse leaves it.
def rites_from_tree(root)
  flat = []
  walk = ->(i) { flat << i; i.reps.each(&walk) }
  walk.call(root)
  with_lv = flat.any?(&:lv)
  flat.map do |i|
    code = i.iseq.byteslice(0, i.ilen)
    catches = Array.new(i.clen) do |n|
      type, from, to, target = i.iseq.byteslice(i.ilen + 13 * n, 13).unpack('CNNN')
      RiteBinary::RawCatch.new(type: type, begin_addr: from, end_addr: to, target: target)
    end
    pool = i.pool.map do |kind, v|
      case kind
      when :i32 then RiteBinary::PoolEntry.new(:int32, v)
      when :i64 then RiteBinary::PoolEntry.new(:int64, v)
      when :bigint then RiteBinary::PoolEntry.new(:bigint, v.byteslice(1..))
      else RiteBinary::PoolEntry.new(kind, v)
      end
    end
    debug = i.debug.map do |first, name, _size, lines|
      RiteBinary::DebugFile.new(first, name.dup.force_encoding(Encoding::UTF_8), RiteBinary::LINE_PACKED_MAP, lines)
    end
    RiteBinary::RiteIrep.new(nlocals: i.nlocals, nregs: i.nregs, rlen: i.reps.size, iseq: code, catch_handlers: catches,
                             pool: pool, syms: i.syms, lv: with_lv ? (i.lv || []) : nil, debug_files: debug)
  end
end

# [ireps (label => Irep), root_label] for +src_paths+ compiled by mrbc.
# +emitter+ false opts into native mrbc when available, except under BC2CPP_MRBC_RB=verify. Analysis reads normally use
# the default emitter too: a native parser failure must not discard linked Ruby method overrides.
def compile_ireps(src_paths, symbol, out_dir, mrbc: MRBC, emitter: true, cache: IrepCache.directory_for_sources(src_paths))
  load_ireps(run_mrbc(src_paths, symbol, out_dir, mrbc: mrbc, emitter: emitter), cache: cache)
end

CATCH_TYPES = { 0 => :rescue, 1 => :ensure }.freeze

# Labels are the numbers `mrbc -B -S` gave each irep (`<sym>_irep_<n>`), and
# generated C++ names embed them, so the counter must stay bug-for-bug: root 0;
# an irep with k children reserves k more numbers per child before descending
# (src/cdump.c cdump_irep_struct), starting from 1.
def assign_irep_labels(rites, pos, label, counter, labels, children)
  labels[pos] = label.to_s
  first = counter[0]
  rlen = rites[pos].rlen
  nxt = pos + 1
  rlen.times do |i|
    counter[0] += rlen
    children[pos] << nxt
    nxt = assign_irep_labels(rites, nxt, first + i, counter, labels, children)
  end
  nxt
end

# A pool entry in the shape passes consume: a String for a string literal,
# else `{ type:, raw: }` with `raw` the C initializer text `mrbc -S` printed.
def irep_pool_entry(entry)
  case entry.kind
  when :str then pool_string(entry.value)
  when :int32 then { type: :int32, raw: ".i32=#{entry.value}" }
  when :int64
    # mrbc -S narrows an int64 that fits into int32.
    if entry.value.between?(-0x8000_0000, 0x7fff_ffff)
      { type: :int32, raw: ".i32=#{entry.value}" }
    else
      { type: :int64, raw: ".i64=#{entry.value}" }
    end
  when :float then { type: :float, raw: ".f=#{c_double(entry.value)}" }
  when :bigint
    bytes = [entry.value.bytesize - 1].pack('C') + entry.value
    # `base` is signed (negative = negative literal) and `digits` are ASCII in
    # that base, exactly what vm.c's OP_LOADL hands to mrb_bint_new_str.
    { type: :bigint, raw: "\"#{bytes.unpack('C*').map { |b| format('\\x%02x', b) }.join}\"",
      base: entry.value.unpack1('c'), digits: entry.value.byteslice(1..) }
  else raise "bc2cpp: unknown pool entry kind #{entry.kind}"
  end
end

# ASCII text stays UTF-8; anything else is raw bytes, as the string
# consumers (c_string_literal) already expect.
def pool_string(bytes)
  bytes = bytes.dup
  bytes.force_encoding(bytes.ascii_only? ? Encoding::UTF_8 : Encoding::BINARY)
end

def c_double(value)
  return value.nan? ? 'nan' : (value.positive? ? 'inf' : '-inf') unless value.finite?

  format('%.17g', value)
end

def symbol_name(bytes)
  bytes && bytes.dup.force_encoding(Encoding::UTF_8)
end

# The whole Irep tree of a RITE image: [ireps (label => Irep), root_label].
def load_ireps(image, cache: ENV['BC2CPP_IREP_CACHE_DIR'])
  decoded = cache.nil? || cache.empty? ? decode_ireps(image) : IrepCache.fetch(image.bytes, cache) { decode_ireps(image) }
  # Attached after the cache fetch: the cache holds only the decoded tree (see class_scope.rb).
  ClassScope.attach(decoded[0], decoded[1], image.annotations) if image.respond_to?(:annotations)
  decoded
end

def decode_ireps(image)
  rites = (image.respond_to?(:rites) && image.rites) || RiteBinary.parse(image.bytes)
  labels = Array.new(rites.length)
  children = Array.new(rites.length) { [] }
  assign_irep_labels(rites, 0, 0, [1], labels, children)

  # Children before their parent (the order `mrbc -S` printed them in): passes
  # iterate the label => Irep hash, so its order shows in generated output.
  post_order = []
  emit = lambda do |pos|
    children[pos].each { |child| emit.call(child) }
    post_order << pos
  end
  emit.call(0)

  ireps = {}
  post_order.each do |pos|
    rite = rites[pos]
    insns, file = InsnDecoder.decode(rite)
    ireps[labels[pos]] = Irep.new(
      label: labels[pos], nlocals: rite.nlocals, nregs: rite.nregs,
      pool: rite.pool.map { |entry| irep_pool_entry(entry) },
      syms: rite.syms.map { |name| symbol_name(name) },
      reps: children[pos].map { |child| labels[child] },
      lv: (rite.lv || []).map { |name| symbol_name(name) },
      instructions: insns, file: file,
      catch_handlers: rite.catch_handlers.map do |h|
        type = CATCH_TYPES.fetch(h.type) { raise "bc2cpp: unknown catch handler type #{h.type}" }
        CatchHandler.new(type: type, begin_addr: h.begin_addr, end_addr: h.end_addr, target: h.target)
      end
    )
  end
  ireps.each_value { |irep| irep.tree = ireps }
  [ireps, labels.first]
end

# DFS pre-order of the tree (root, then each rep in order, recursively before
# the next sibling); the order the RITE binary lists the ireps in.
def dfs_order(ireps, root_label)
  order = []
  visit = lambda do |label|
    order << label
    ireps.fetch(label).reps.each { |child| visit.call(child) }
  end
  visit.call(root_label)
  order
end

# Unescapes a C string literal body read from native sources (mrb_define_*
# names); not used on mrbc output.
def unescape_c_string(s)
  s.gsub(/\\x([0-9a-fA-F]{2})/) { [Regexp.last_match(1)].pack('H2') }
   .gsub('\\\\', '\\').gsub('\\"', '"').gsub('\\n', "\n").gsub('\\t', "\t")
end
