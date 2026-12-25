#!/usr/bin/env ruby
# Path B link-time optimization: the assembly of a slim object (-fno-fat-lto-objects, docs/notes/pathb-lto.md).
#   scripts/pathb-lto-stub.rb -o OUT.s --payload=FILE.gz [--helpers=FILE.o] [--target=mingw64|csky|macos|arm64] UNIT.ir
# A slim object has the unit's IR (section .nfcxx.lto, the bytes of FILE.gz) and no code: the link compiles it. What it does
# have is the unit's symbols, so that the linker treats it as it would the compiled object when scripts/pathb-lto.rb asks it
# which archive members a link takes and which files name which symbols:
#   - each external definition is a label of the right kind (function, object, thread-local object), global or weak;
#   - each symbol the unit refers to and does not define is an undefined symbol (its address read through the GOT, in code
#     that never runs), weak when the unit declares it weak.
# Only what an external definition reaches counts, as scripts/pathb-ir-opt.rb --prune-unused keeps it: an inline function
# of a header that nothing uses is not compiled, so what it refers to is not needed.
# --target=mingw64: the assembly of a COFF object (coff below). --target=csky: bare-metal C-SKY,
# where an undefined symbol is a word of data and a thread-local X is __emutls_v.X.
# --target=macos: the assembly of an arm64 Mach-O object (macho below).
# --target=arm64: ELF for arm64 Linux, x86-64's but for the instructions that name an undefined symbol.
# Exit status: 0 written; 3 the IR has a form the merge does not know (the caller then builds an ordinary object); 2 usage.
require_relative "pathb-lto-merge"

module PathbLtoStub
  module_function

  NEEDS_FLTO = "__nfcxx_slim_object_link_with_flto"

  def sym(quoted)
    quoted   # the IR quotes names as the assembler does
  end

  # The stub for Windows x64. DEFS: [name, kind, linkage, read-only] of each definition; REFS: name => weak; TLS: the names
  # that are thread-local. As scripts/pathb-ssa-build has them for the compiled object: an inline definition is a COMDAT section
  # of its own (the linker keeps one of a section's name, so the name must be g++'s too), an __attribute__((weak)) one a weak
  # external, a thread-local variable X is __emutls_v.X. An undefined symbol is a word of data with its address, which a DLL's
  # variable can fill as well.
  def coff(defs, refs, tls)
    name = ->(n) { tls[n] ? "\"__emutls_v.#{n[1..]}" : n }
    s = +""
    # (gas names a weak external after the unit's first global symbol: a strong one is in no other unit)
    defs.sort_by.with_index { |d, i| [d[2] == :strong ? 0 : 1, i] }.each do |n, kind, linkage, readonly|
      n = name.(n)
      if linkage == :weak
        section = kind == :function ? "text" : (readonly ? "rdata" : "data")
        flags = { "text" => "xr", "data" => "dw", "rdata" => "dr" }.fetch(section)
        s << "\t.section \".#{section}$#{n[1...-1]}\",\"#{flags}\"\n\t.linkonce discard\n"
      else
        s << (kind == :function ? "\t.text\n" : "\t.data\n")
      end
      s << "\t#{linkage == :weakattr ? ".weak" : ".globl"} #{n}\n"
      s << "\t.def #{n}\n\t.scl 2\n\t.type 32\n\t.endef\n" if kind == :function
      s << "#{n}:\n" << (kind == :function ? "\tret\n" : "\t.zero 8\n")
    end
    s << "\t.data\n"
    refs.each { |n, weak| s << (weak ? "\t.weak #{name.(n)}\n" : "") << "\t.quad #{name.(n)}\n" }
    s << "\t.quad #{NEEDS_FLTO}\n"
  end

  # The stub for macOS arm64, with the arguments of coff: a name has an underscore in front, an inline definition is a
  # .weak_definition, a weak reference a .weak_reference. An undefined symbol is a word of data with its address, which dyld or
  # the linker fills; a thread-local one is a descriptor, whose address only code can take.
  def macho(defs, refs, tls)
    name = ->(n) { "\"_#{n[1..]}" }
    text = +"\t.text\n\t.p2align 2\n"
    data = +"\t.data\n\t.p2align 3\n"
    thread = +""
    defs.each do |n, kind, linkage, _readonly|
      label = "\t.globl #{name.(n)}\n#{"\t.weak_definition #{name.(n)}\n" unless linkage == :strong}#{name.(n)}:\n"
      if kind == :function then text << label << "\tret\n"
      elsif tls[n]
        init = "\"_#{n[1...-1]}$tlv$init\""
        thread << "\t.section __DATA,__thread_data,thread_local_regular\n\t.p2align 3\n#{init}:\n\t.quad 0\n" \
                  "\t.section __DATA,__thread_vars,thread_local_variables\n#{label}\t.quad __tlv_bootstrap\n\t.quad 0\n\t.quad #{init}\n"
      else data << label << "\t.quad 0\n"
      end
    end
    refs.each do |n, weak|
      into = tls[n] ? text : data
      into << "\t.weak_reference #{name.(n)}\n" if weak
      into << (tls[n] ? "\tadrp x0, #{name.(n)}@TLVPPAGE\n\tldr x0, [x0, #{name.(n)}@TLVPPAGEOFF]\n" : "\t.quad #{name.(n)}\n")
    end
    data << "\t.quad _#{NEEDS_FLTO}\n"
    text << "\tret\n" << data << thread << "\t.subsections_via_symbols\n"
  end

  def main(argv)
    out = nil
    payload = nil
    helpers = nil
    file = nil
    windows = false
    csky = false
    macos = false
    arm64 = false
    argv.each_with_index do |a, i|
      if a == "-o" then out = argv[i + 1]
      elsif a.start_with?("--payload=") then payload = a.delete_prefix("--payload=")
      elsif a.start_with?("--helpers=") then helpers = a.delete_prefix("--helpers=")
      elsif a == "--target=mingw64" then windows = true
      elsif a == "--target=csky" then csky = true
      elsif a == "--target=macos" then macos = true
      elsif a == "--target=arm64" then arm64 = true
      elsif i > 0 && argv[i - 1] == "-o" then nil
      else file = a
      end
    end
    unless out && payload && file && File.file?(file)
      warn("usage: pathb-lto-stub.rb -o OUT.s --payload=FILE.gz [--helpers=FILE.o] UNIT.ir")
      return 2
    end
    unit = PathbLtoMerge.parse_unit(file, 0)
    if unit.why
      warn("pathb-lto-stub: #{file}: #{unit.why}")
      return 3
    end
    defs = {}
    weak_decl = {}
    thread = {}
    unit.forms.each do |f|
      first = f.text[/\A[^\n]*/]
      case f.head
      when "function", "data" then defs[f.name] ||= f
      when "global"
        thread[f.name] = true if first.gsub(PathbLtoMerge::STRING, "S").include?(" (thread)")
        if f.decl then weak_decl[f.name] = true if f.linkage == :weak
        else defs[f.name] ||= f
        end
      when "declare" then weak_decl[f.name] = true
      end
    end
    # what the external definitions reach
    queue = []
    thunks = {}
    calls = PathbLtoMerge.thunk_calls(unit.forms)
    unit.forms.each do |f|
      case f.head
      when "alias"
        queue << f.extra
      when "x87-thunk"
        bare = f.name[1...-1]
        if macos && f.extra.start_with?("entry") && f.text.gsub(PathbLtoMerge::STRING, "S").include?(" weak ")
          # (an inline function: kept when it is reached. The runtime archive of this target has none of the helpers that
          # the long double functions of libc++'s headers would name)
          thunks[f.name] = "\"__nfcxx_ldr_#{bare}\""
          next
        end
        queue << f.name << "\"__nfcxx_ldr_#{bare}\""
      when "function", "global"
        next if f.decl
        rooted = f.linkage == :strong || f.linkage == :weakattr
        rooted ||= f.head == "function" && f.text.lines.first(16).any? { |l| l.start_with?("  (constructor", "  (destructor", "  (used)") }
        rooted ||= thread[f.name]
        rooted ||= f.name.start_with?("\"_ZTV")   # a vtable, as the pruning keeps the ones whose class may be used elsewhere
        queue << f.name if rooted
      end
    end
    seen = {}
    refs = {}
    until queue.empty?
      n = queue.pop
      next if seen[n]
      seen[n] = true
      queue << thunks[n] if thunks[n]
      f = defs[n]
      next unless f
      f.text.scan(PathbLtoMerge::REF) do |sigil, name|
        next if sigil.empty?
        if defs.key?(name) then queue << name unless seen[name]
        else
          refs[name] = true
          queue << calls[name] if calls[name]   # (one of this unit's own)
        end
      end
    end
    # (a call through an x87 thunk names the thunk, which the compiled unit defines itself: __nfcxx_x87c_F calls F,
    # scripts/pathb-x87-thunks.rb)
    entries = unit.forms.select { |f| f.head == "x87-thunk" && f.extra.start_with?("entry") }.to_h { |f| [f.name, true] }
    refs.keys.each do |name|
      refs.delete(name) if helpers && name.start_with?("\"__nfcxx_vh_")   # (stored next to the IR, and the link adds them)
      next unless name.start_with?("\"__nfcxx_x87")
      refs.delete(name)
      callee = calls[name]
      refs[callee] = true if callee && !defs.key?(callee) && !entries[callee]
    end
    if windows || macos
      made = {}
      list = []
      unit.forms.each do |f|
        if %w[function global].include?(f.head)
          next if f.decl || f.linkage == :static || !seen[f.name] || made[f.name]
          first = f.text[/\A[^\n]*/].gsub(PathbLtoMerge::STRING, "S")
          list << [f.name, f.head == "function" ? :function : :object, f.linkage, first.include?(" (rodata)")]
        elsif f.head == "alias" && !made[f.name]
          list << [f.name, f.text.include?(" object") ? :object : :function, f.linkage == :weak ? :weakattr : :strong, false]
        elsif f.head == "x87-thunk" && f.extra.start_with?("entry") && !made[f.name] && (seen[f.name] || !thunks[f.name])
          list << [f.name, :function, f.text.gsub(PathbLtoMerge::STRING, "S").include?(" weak ") ? :weak : :strong, false]
        else next
        end
        made[f.name] = true
      end
      undefined = refs.keys.reject { |n| made[n] }.to_h { |n| [n, weak_decl[n]] }
      if macos
        s = +"\t.section __LLVM,__nfcxx_lto\n\t.incbin \"#{payload}\"\n"
        s << "\t.section __LLVM,__nfcxx_lto_vh\n\t.incbin \"#{helpers}\"\n" if helpers
        File.binwrite(out, s << macho(list, undefined, thread))
        return 0
      end
      s = +"\t.section .nfcxx.lto,\"e\"\n\t.incbin \"#{payload}\"\n"
      s << "\t.section .nfcxx.lto.vh,\"e\"\n\t.incbin \"#{helpers}\"\n" if helpers
      s << coff(list, undefined, thread)
      File.binwrite(out, s)
      return 0
    end
    s = +"\t.section .nfcxx.lto,\"e\",@progbits\n\t.incbin \"#{payload}\"\n"
    s << "\t.section .nfcxx.lto.vh,\"e\",@progbits\n\t.incbin \"#{helpers}\"\n" if helpers
    text = +""
    data = +""
    tdata = +""
    emit = lambda do |name, kind, weak|
      if csky && kind == :tls
        kind = :object
        name = "\"__emutls_v.#{name[1..]}"
      end
      into = kind == :function ? text : (kind == :tls ? tdata : data)
      type = kind == :function ? "@function" : (kind == :tls ? "@tls_object" : "@object")
      into << "\t#{weak ? ".weak" : ".globl"} #{sym(name)}\n\t.type #{sym(name)}, #{type}\n#{sym(name)}:\n"
      into << "\t.zero 8\n" unless kind == :function
    end
    defined = {}
    unit.forms.each do |f|
      next unless %w[function global].include?(f.head) && !f.decl && f.linkage != :static && seen[f.name] && !defined[f.name]
      defined[f.name] = true
      emit.(f.name, f.head == "function" ? :function : (thread[f.name] ? :tls : :object), f.linkage != :strong)
    end
    unit.forms.each do |f|
      if f.head == "alias" && !defined[f.name]
        defined[f.name] = true
        emit.(f.name, f.text.include?(" object") ? :object : :function, f.linkage == :weak)
      elsif f.head == "x87-thunk" && f.extra.start_with?("entry") && !defined[f.name]
        defined[f.name] = true
        emit.(f.name, :function, f.text.gsub(PathbLtoMerge::STRING, "S").include?(" weak "))
      end
    end
    # the undefined symbols: an address through the GOT each (code that never runs), which a program, a position-independent
    # one and a shared object can all link, whatever defines the symbol
    got = lambda do |name, tls|
      next "\tmovq #{name}@#{tls ? "gottpoff" : "GOTPCREL"}(%rip), %rax\n" unless arm64
      page, low = tls ? %w[gottprel gottprel_lo12] : %w[got got_lo12]
      "\tadrp x0, :#{page}:#{name}\n\tldr x0, [x0, :#{low}:#{name}]\n"
    end
    refs.each_key do |name|
      next if defined[name]
      if csky
        name = "\"__emutls_v.#{name[1..]}" if thread[name]
        data << (weak_decl[name] ? "\t.weak #{sym(name)}\n" : "") << "\t.balign 4\n\t.long #{sym(name)}\n"
        next
      end
      text << "\t.weak #{sym(name)}\n" if weak_decl[name]
      text << got.(sym(name), thread[name])
    end
    # A slim object linked as it is would give a program of empty functions. This symbol, which nothing defines, makes such
    # a link fail by name; scripts/pathb-lto.rb defines it for the one link it runs on the slim objects themselves.
    if csky then data << "\t.balign 4\n\t.long #{NEEDS_FLTO}\n"
    else text << got.(NEEDS_FLTO, false)
    end
    s << "\t.text\n" << text << (csky ? "\trts\n" : "\tret\n")
    s << "\t.data\n" << data unless data.empty?
    s << "\t.section .tdata,\"awT\",@progbits\n" << tdata unless tdata.empty?
    s << "\t.section .note.GNU-stack,\"\",@progbits\n"
    File.binwrite(out, s)
    0
  end
end

exit(PathbLtoStub.main(ARGV)) if $PROGRAM_NAME == __FILE__
