#!/usr/bin/env ruby
# Path B link-time optimization: the assembly of a slim object (-fno-fat-lto-objects, docs/notes/pathb-lto.md).
#   scripts/pathb-lto-stub.rb -o OUT.s --payload=FILE.gz [--helpers=FILE.o] UNIT.ir
# A slim object has the unit's IR (section .nfcxx.lto, the bytes of FILE.gz) and no code: the link compiles it. What it does
# have is the unit's symbols, so that the linker treats it as it would the compiled object when scripts/pathb-lto.rb asks it
# which archive members a link takes and which files name which symbols:
#   - each external definition is a label of the right kind (function, object, thread-local object), global or weak;
#   - each symbol the unit refers to and does not define is an undefined symbol (its address read through the GOT, in code
#     that never runs), weak when the unit declares it weak.
# Only what an external definition reaches counts, as scripts/pathb-ir-opt.rb --prune-unused keeps it: an inline function
# of a header that nothing uses is not compiled, so what it refers to is not needed.
# Exit status: 0 written; 3 the IR has a form the merge does not know (the caller then builds an ordinary object); 2 usage.
require_relative "pathb-lto-merge"

module PathbLtoStub
  module_function

  NEEDS_FLTO = "__nfcxx_slim_object_link_with_flto"

  def sym(quoted)
    quoted   # the IR quotes names as the assembler does
  end

  def main(argv)
    out = nil
    payload = nil
    helpers = nil
    file = nil
    argv.each_with_index do |a, i|
      if a == "-o" then out = argv[i + 1]
      elsif a.start_with?("--payload=") then payload = a.delete_prefix("--payload=")
      elsif a.start_with?("--helpers=") then helpers = a.delete_prefix("--helpers=")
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
    unit.forms.each do |f|
      case f.head
      when "alias"
        queue << f.extra
      when "x87-thunk"
        bare = f.name[1...-1]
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
      f = defs[n]
      next unless f
      f.text.scan(PathbLtoMerge::REF) do |sigil, name|
        next if sigil.empty?
        if defs.key?(name) then queue << name unless seen[name]
        else refs[name] = true
        end
      end
    end
    s = +"\t.section .nfcxx.lto,\"e\",@progbits\n\t.incbin \"#{payload}\"\n"
    s << "\t.section .nfcxx.lto.vh,\"e\",@progbits\n\t.incbin \"#{helpers}\"\n" if helpers
    text = +""
    data = +""
    tdata = +""
    emit = lambda do |name, kind, weak|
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
    # (a call through an x87 thunk names the thunk, which the compiled unit defines itself: __nfcxx_x87c_F calls F,
    # scripts/pathb-x87-thunks.rb)
    refs.keys.each do |name|
      next unless name.start_with?("\"__nfcxx_x87")
      refs.delete(name)
      callee = name[/\A"__nfcxx_x87c_(.+)"\z/, 1]
      refs["\"#{callee}\""] = true if callee && !defs.key?("\"#{callee}\"")
    end
    refs.each_key do |name|
      next if defined[name]
      text << "\t.weak #{sym(name)}\n" if weak_decl[name]
      text << "\tmovq #{sym(name)}@#{thread[name] ? "gottpoff" : "GOTPCREL"}(%rip), %rax\n"
    end
    # A slim object linked as it is would give a program of empty functions. This symbol, which nothing defines, makes such
    # a link fail by name; scripts/pathb-lto.rb defines it for the one link it runs on the slim objects themselves.
    text << "\tmovq #{NEEDS_FLTO}@GOTPCREL(%rip), %rax\n"
    s << "\t.text\n" << text << "\tret\n"
    s << "\t.data\n" << data unless data.empty?
    s << "\t.section .tdata,\"awT\",@progbits\n" << tdata unless tdata.empty?
    s << "\t.section .note.GNU-stack,\"\",@progbits\n"
    File.binwrite(out, s)
    0
  end
end

exit(PathbLtoStub.main(ARGV)) if $PROGRAM_NAME == __FILE__
