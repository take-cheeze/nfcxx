#!/usr/bin/env ruby
# frozen_string_literal: true

# pathb-ircount.rb: block counters for instruction counts per source line (docs/notes/profile-ir.md).
#
#   pathb-ircount.rb [--mode=clone|cold|gated|always|nop] IN.s OUT.s
#
# Rewrites the x86-64 assembly QBE wrote for a Path B unit. Each function QBE emitted (a `NAME:` label up to its
# `/* end function NAME */`) is cut into segments: straight-line runs of instructions that start at a label, after a call,
# after a conditional jump, or after a jump or return. A segment's instructions all run once each time it is entered, so
# one counter per segment gives the count of every instruction in it. A counter is `addq $1, .Lnfcxx_ir_cnt+8*N(%rip)`, put
# before the segment's first instruction (after an endbr64, which must stay first at an indirect branch target).
#
# Whether the counters count is decided at start-up (the runtime sets .Lnfcxx_ir_on when NFCXX_PROFILE_IR names a file). The
# modes differ in where that flag is tested (docs/notes/profile-ir.md, "Cost", has the measurements):
#   clone   (default) the function as QBE wrote it, plus a counted copy NAME.nfcxx_ir; the original tests the flag once at entry
#           and jumps to the copy when it is set. Off: two instructions a call. On: the cost of always, and twice the code.
#           A function with an indirect jump (its jump table names the original's labels) is counted with cold instead.
#   cold    each segment tests the flag and, when set, jumps to an out-of-line update and back (.text.unlikely.nfcxx_ir).
#   gated   each segment tests the flag and jumps over the update when it is clear.
#   always  the update with no test: it counts whether or not a file is written.
#   nop     an 8-byte nop in the place of the update: what the code size alone costs (counts nothing; for measurement).
#
# The update writes the flags. QBE computes the flags a jump tests in the jump's own block, so they are dead at a label, after
# a call (the callee clobbers them) and after a conditional jump (QBE follows it by a jmp or a label). A segment whose first
# instruction reads the flags anyway (a jcc, setcc, cmovcc, adc, sbb ...) leaves its whole function uncounted, with a warning.
#
# The debug info gives the lines: the `.loc FILE LINE` directives (Path B with -g) and `.file N "PATH"`, read in text order
# per section, as the assembler builds the line table from them. For each segment the rewriter records, per (file, line),
# how many of its instructions the line table gives that line, and each direct call or tail jump it makes. The tables go into
# the object with the counters and a descriptor that an .init_array entry registers with the runtime (lib/prof/nfcxx_ir.c,
# __nfcxx_ir_register, a weak reference: without the runtime the counters stay off), which turns counts into Ir at exit.

mode = "clone"
storage = "global"
args = ARGV.reject do |a|
  (a.start_with?("--mode=") && (mode = a.delete_prefix("--mode="))) ||
    (a.start_with?("--storage=") && (storage = a.delete_prefix("--storage=")))
end
unless args.length == 2 && %w[clone cold gated always nop].include?(mode) && %w[global tls atomic].include?(storage)
  warn "usage: pathb-ircount.rb [--mode=clone|cold|gated|always|nop] [--storage=global|tls|atomic] IN.s OUT.s"
  exit 2
end
src, dst = args
lines = File.read(src).lines.map(&:chomp)

# the update of counter N, by where the counters live (docs/notes/profile-ir.md, "Counter storage")
UPDATE = case storage
         when "tls" then ->(n) { "\taddq $1, %fs:__nfcxx_ir_tcnt@tpoff+#{8 * n}" } # this thread's (local-exec: executables only)
         when "atomic" then ->(n) { "\tlock addq $1, .Lnfcxx_ir_cnt+#{8 * n}(%rip)" }
         else ->(n) { "\taddq $1, .Lnfcxx_ir_cnt+#{8 * n}(%rip)" }
         end

FLAG_READERS = /\A(j(?!mp\b)[a-z]+|set[a-z]+|cmov[a-z]+|adc[bwlq]?|sbb[bwlq]?|rc[lr][bwlq]?|pushf[wq]?|lahf|cmc)\b/.freeze

strings = {} # string -> its offset in the blob, in insertion order
blob_off = 0
str = lambda do |s|
  next strings[s] if strings.key?(s)

  strings[s] = blob_off
  blob_off += s.bytesize + 1
  strings[s]
end
str.call("???")

files = {}            # .file number -> path
loc = Hash.new { |h, k| h[k] = [nil, 0] } # section -> [path, line]
section = ".text"
sec_stack = []
prev_section = ".text"

nseg = 0
costs = []  # [seg, fn, file, line, ninstr]
calls = []  # [seg, fn, file, line, callee]
out = []
skipped = []

def instruction?(t)
  !t.empty? && !t.start_with?(".", "/*", "#") && !t.end_with?(":")
end

def label?(t)
  t.end_with?(":") && !t.include?(" ")
end

i = 0
while i < lines.length
  l = lines[i]
  t = l.strip
  # sections and debug directives outside and inside functions
  case t
  when /\A\.file\s+(\d+)\s+"(.*)"\z/ then files[Regexp.last_match(1).to_i] = Regexp.last_match(2).gsub('\\"', '"').gsub("\\\\", "\\")
  when ".text", ".data", ".bss" then prev_section, section = section, t
  when /\A\.section\s+([^,\s]+)/ then prev_section, section = section, Regexp.last_match(1)
  when /\A\.pushsection\s+([^,\s]+)/ then sec_stack.push(section); section = Regexp.last_match(1)
  when ".popsection" then section = sec_stack.pop || ".text"
  when ".previous" then section, prev_section = prev_section, section
  when /\A\.loc\s+(\d+)\s+(\d+)/ then loc[section] = [files[Regexp.last_match(1).to_i], Regexp.last_match(2).to_i]
  end

  name = t.end_with?(":") && !t.start_with?(".L") && label?(t) ? t.delete_suffix(":") : nil
  stop = name && (i + 1...lines.length).find { |k| lines[k].strip == "/* end function #{name} */" }
  unless stop
    out << l
    i += 1
    next
  end

  # One QBE function, lines i..stop: plan its segments on a copy of the line state, then emit.
  fn = str.call(name)
  body = lines[i..stop]
  sec = section
  st_loc = loc.dup
  st_loc.default_proc = loc.default_proc
  st_sec = section
  plan = []        # per body line: segment number to put before it (nil: none)
  seg_cost = []    # [seg, file, line] counts
  seg_calls = []
  cur = nil        # the open segment, or nil when the next instruction starts one
  bad = nil
  body.each_with_index do |bl, k|
    bt = bl.strip
    case bt
    when /\A\.loc\s+(\d+)\s+(\d+)/ then st_loc[st_sec] = [files[Regexp.last_match(1).to_i], Regexp.last_match(2).to_i]
    when /\A\.file\s+(\d+)\s+"(.*)"\z/ then files[Regexp.last_match(1).to_i] = Regexp.last_match(2)
    when ".text", ".data", ".bss" then st_sec = bt
    when /\A\.section\s+([^,\s]+)/ then st_sec = Regexp.last_match(1)
    end
    if label?(bt) && k > 0
      cur = nil
      next
    end
    next unless instruction?(bt)
    next if bt == "lock" || bt == "rep" # a prefix on a line of its own

    mn = bt.split(/\s+/, 2)[0]
    if cur.nil?
      bad ||= "#{name}: a block starts with #{mn}, which reads the flags" if mn.match?(FLAG_READERS)
      cur = nseg + plan.compact.length
      # the update goes after an endbr64 at the start of the segment, else before the instruction
      plan[mn.start_with?("endbr") ? k + 1 : k] = cur
    end
    path, ln = st_loc[st_sec]
    seg_cost << [cur, path ? str.call(path) : 0, ln]
    case mn
    when /\Acall/
      target = bt.split(/\s+/, 2)[1].to_s
      seg_calls << [cur, path ? str.call(path) : 0, ln, str.call(target.sub(/@PLT\z/, ""))] unless target.start_with?("*")
      cur = nil
    when "jmp"
      target = bt.split(/\s+/, 2)[1].to_s
      if !target.start_with?("*", ".L")
        seg_calls << [cur, path ? str.call(path) : 0, ln, str.call(target.sub(/@PLT\z/, ""))] # a tail call
      end
      cur = nil
    when /\Aj/, /\Aret/, "ud2", "hlt"
      cur = nil
    end
  end

  if bad
    skipped << bad
    body.each { |bl| out << bl }
    loc = st_loc
    section = st_sec
    i = stop + 1
    next
  end

  # clone: the function as QBE wrote it, which jumps at entry to a counted copy when counting is on. A function with an
  # indirect jump (a jump table holds the original's labels) is counted in place instead (cold).
  fmode = mode
  fmode = "cold" if mode == "clone" && body.any? { |bl| bl.strip.match?(/\Ajmp\s+\*/) }
  if fmode == "clone"
    cname = "#{name}.nfcxx_ir"
    first = body.each_index.find { |k| k.positive? && instruction?(body[k].strip) }
    at = body[first].strip.start_with?("endbr") ? first + 1 : first
    body.each_with_index do |bl, k|
      out << "\tcmpb $0, .Lnfcxx_ir_on(%rip)" << "\tjne #{cname}" if k == at
      out << bl
    end
    local = body.filter_map { |bl| bl.strip.delete_suffix(":") if label?(bl.strip) && bl.strip.start_with?(".L") }.to_h { |x| [x, "#{x}_ir"] }
    # the copy takes the function's code and its exception table (.gcc_except_table: label differences, so the renamed copy
    # describes the clone); other sections (the comdat DW.ref.* personality pointers) are defined once, by the original
    csec = sec
    body.each_with_index do |bl, k|
      bt = bl.strip
      next if bt == "/* end function #{name} */"

      case bt
      when ".text", ".data", ".bss" then csec = bt
      when /\A\.section\s+([^,\s]+)/ then csec = Regexp.last_match(1)
      end
      next unless csec == sec || csec == ".gcc_except_table"
      next if bt.match?(/\A\.(hidden|weak|globl|local)\s/)

      out << UPDATE.call(plan[k]) if plan[k]
      if k.zero?
        out << "#{cname}:"
      elsif bt == ".type #{name}, @function"
        out << ".type #{cname}, @function"
      elsif bt == ".size #{name}, .-#{name}"
        out << ".size #{cname}, .-#{cname}"
      else
        out << bl.gsub(/\.L[\w.$]+/) { |x| local.fetch(x, x) }
      end
    end
  end

  # emit, with the updates
  stubs = []
  body.each_with_index do |bl, k|
    next if fmode == "clone"

    s = plan[k]
    if s
      case fmode
      when "cold"
        out << "\tcmpb $0, .Lnfcxx_ir_on(%rip)" << "\tjne .Lnfcxx_ir_c#{s}" << ".Lnfcxx_ir_r#{s}:"
        stubs << ".Lnfcxx_ir_c#{s}:" << UPDATE.call(s) << "\tjmp .Lnfcxx_ir_r#{s}"
      when "gated"
        out << "\tcmpb $0, .Lnfcxx_ir_on(%rip)" << "\tje .Lnfcxx_ir_s#{s}" << UPDATE.call(s) <<
          ".Lnfcxx_ir_s#{s}:"
      when "always"
        out << UPDATE.call(s)
      when "nop"
        out << "\t.byte 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00"
      end
    end
    out << bl
  end
  # cold: the updates, out of the way of the code that runs when counting is off
  out << "\t.pushsection .text.unlikely.nfcxx_ir,\"ax\",@progbits" << stubs << "\t.popsection" unless stubs.empty?
  out.flatten!
  nseg += plan.compact.length
  # merge the instructions of one (segment, file, line)
  seg_cost.tally.each { |(sg, f, ln), n| costs << [sg, fn, f, ln, n] }
  seg_calls.tally.each { |(sg, f, ln, callee), n| n.times { calls << [sg, fn, f, ln, callee] } }
  loc = st_loc
  section = st_sec
  i = stop + 1
end

skipped.each { |m| warn "pathb-ircount: #{m}; the function is not counted" }

if nseg.positive?
  esc = lambda do |s|
    s.bytes.map { |b| b == 34 || b == 92 || b < 32 || b > 126 ? format("\\%03o", b) : b.chr }.join
  end
  out << "" << "/* pathb-ircount: #{nseg} counters (#{mode}, #{storage}) */"
  out << "\t.section .rodata.nfcxx_ir,\"a\""
  out << ".Lnfcxx_ir_str:"
  strings.each_key { |s| out << "\t.asciz \"#{esc.call(s)}\"" }
  out << ".Lnfcxx_ir_strings_end:"
  out << "\t.balign 4"
  out << ".Lnfcxx_ir_cost:"
  costs.each { |c| out << "\t.long #{c.join(", ")}" }
  out << ".Lnfcxx_ir_call:"
  calls.each { |c| out << "\t.long #{c.join(", ")}" }
  out << "\t.long 0"
  out << "\t.data"
  out << "\t.balign 8"
  # the descriptor (struct nfcxx_ir_desc in lib/prof/nfcxx_ir.c, version 2)
  out << ".Lnfcxx_ir_desc:"
  out << "\t.quad 2, #{nseg}, .Lnfcxx_ir_cnt, .Lnfcxx_ir_on, .Lnfcxx_ir_str, .Lnfcxx_ir_cost, #{costs.length}, " \
         ".Lnfcxx_ir_call, #{calls.length}, 0, #{%w[global tls atomic].index(storage)}, " \
         "#{storage == "tls" ? ".Lnfcxx_ir_tls" : "0"}, .Lnfcxx_ir_strings_end-.Lnfcxx_ir_str"
  out << ".Lnfcxx_ir_on:"
  out << "\t.byte 0"
  out << "\t.bss"
  out << "\t.balign 64"
  out << ".Lnfcxx_ir_cnt:"
  out << "\t.zero #{8 * nseg}"
  if storage == "tls"
    # the counters of each thread; the accumulated counts of exited threads are .Lnfcxx_ir_cnt
    out << "\t.section .tbss,\"awT\",@nobits"
    out << "\t.balign 64"
    out << "\t.type __nfcxx_ir_tcnt, @object"
    out << "\t.size __nfcxx_ir_tcnt, #{8 * nseg}"
    out << "__nfcxx_ir_tcnt:"
    out << "\t.zero #{8 * nseg}"
  end
  out << "\t.section .init_array,\"aw\""
  out << "\t.balign 8"
  out << "\t.quad .Lnfcxx_ir_init"
  out << "\t.section .fini_array,\"aw\""
  out << "\t.balign 8"
  out << "\t.quad .Lnfcxx_ir_fini"
  out << "\t.text"
  if storage == "tls"
    # the runtime asks each thread where its counters are
    out << ".Lnfcxx_ir_tls:"
    out << "\tmovq %fs:0, %rax"
    out << "\tleaq __nfcxx_ir_tcnt@tpoff(%rax), %rax"
    out << "\tret"
  end
  # an object unloaded (dlclose) before the counts are written: the runtime copies its counts and tables
  out << "\t.weak __nfcxx_ir_unregister"
  out << ".Lnfcxx_ir_fini:"
  out << "\tmovq __nfcxx_ir_unregister@GOTPCREL(%rip), %rax"
  out << "\ttestq %rax, %rax"
  out << "\tje .Lnfcxx_ir_none"
  out << "\tleaq .Lnfcxx_ir_desc(%rip), %rdi"
  out << "\tjmp *%rax"
  # a weak reference: an object linked without the runtime (no --profile-ir at the link) runs with its counters off
  out << "\t.weak __nfcxx_ir_register"
  out << ".Lnfcxx_ir_init:"
  out << "\tmovq __nfcxx_ir_register@GOTPCREL(%rip), %rax"
  out << "\ttestq %rax, %rax"
  out << "\tje .Lnfcxx_ir_none"
  out << "\tleaq .Lnfcxx_ir_desc(%rip), %rdi"
  out << "\tjmp *%rax"
  out << ".Lnfcxx_ir_none:"
  out << "\tret"
end
File.write(dst, out.join("\n") + "\n")
