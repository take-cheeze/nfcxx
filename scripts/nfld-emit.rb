# frozen_string_literal: true
# nfld's --emit-relocs, -n/-N and --oformat=binary (docs/notes/nfld.md).
module Nfld
  class Options
    # magic: nil, :n (--nmagic) or :N (--omagic)
    attr_accessor :emit_relocs, :magic, :binary
  end

  # --oformat's format: whether the output is to be flat
  def self.binary_format?(format)
    return true if format == "binary"
    return false if format.start_with?("elf")
    raise Unsupported, "--oformat=#{format}: binary or the machine's ELF"
  end

  # What -n and -N ask of the other options, and what none of these options goes with
  def self.check_emit(o)
    if o.relocatable && (o.emit_relocs || o.magic || o.binary)
      raise Unsupported, "-r with --emit-relocs, -n, -N or --oformat=binary: not supported"
    end
    raise Error, "--emit-relocs with --strip-all" if o.emit_relocs && o.strip > 1
    raise Unsupported, "--emit-relocs with --retain-symbols-file: not supported" if o.emit_relocs && !o.retain_file.nil?
    return if o.magic.nil?
    name = o.magic == :N ? "-N" : "-n"
    raise Unsupported, "#{name} with -shared or -pie: not supported (use -static or -no-pie)" if o.shared || o.pie
    o.relro = false
    o.static = true
    o.inputs.reject! { |kind, what| kind == :static && !what }
    o.inputs.unshift([:static, true])
  end

  class Linker
    # The .rela section of each output section that has relocations: [the output section, its table]
    def emitted_relocations
      tables = []
      @outs.each do |out|
        table = "".b
        out.inputs.each { |s| emit_section(table, out, s) unless s.obj.nil? || s.rela.nil? }
        tables << [out, table] unless table.empty?
      end
      tables
    end

    # The symbols of the output's sections, first in the symbol table: section i has number i
    def emit_section_symbols(words)
      @emit_index = {}
      @outs.each { |out| words << 0 << (3 | out.index << 16) << (out.addr & 0xffffffff) << (out.addr >> 32) << 0 << 0 }
    end

    def emit_symbol(sym, number)
      @emit_index[sym] = number
    end

    def emit_section(table, out, s)
      rels = relocations(s)
      if s.records.nil?
        emit_range(table, s, rels, 0, rels.size, s.addr)
      else
        s.records.each { |rec| emit_range(table, s, rels, rec.rel_from, rec.rel_to, s.addr + rec.new_pos - rec.pos) if rec.live }
      end
    end

    # rels[i...n] as the output has them: their places are `by` further, the symbol has its new number, and a symbol that the
    # table does not have is its section's, with the place in the addend. A load through the GOT that was made direct says so.
    def emit_range(table, s, rels, i, n, by)
      obj = s.obj
      text = nil
      words = []
      while i < n
        off = rels[i]
        info = rels[i + 1]
        addend = rels[i + 2]
        type = info & 0xffffffff
        number = info >> 32
        to = 0
        if number != 0
          sym = obj.symbol(number)
          addend = string_addend(sym, addend) if merged?(sym)
          to = @emit_index[sym] if sym.type != STT_SECTION
          if to.nil? || sym.type == STT_SECTION
            of = sym.section
            if of.nil?
              to = 0
              addend += sym.value
            elsif of.out.nil? # (a dropped function, which debug information is about)
              to = 0
              type = 0
              addend = 0
            else
              to = of.out.index
              addend += of.addr - of.out.addr + (sym.type == STT_SECTION ? 0 : sym.value)
            end
          end
          if !@riscv && (type == 41 || type == 42) # (x86-64's GOTPCRELX)
            text ||= obj.bytes(s)
            op = relax_got(text, off, type, sym)
            unless op.nil?
              type = 2 # (R_X86_64_PC32)
              off -= 1 if op[0] == 0xe9
            end
          end
        end
        words << off + by << (to << 32 | type) << addend
        i += 3
      end
      table << words.pack("q<*")
    end

    # -n and -N without a script: -Ttext and the like may put a section before the ones it follows; PT_LOADs are in the order
    # of their addresses, and may not overlap
    def order_magic(loaded)
      @segments = @segments.sort_by { |seg| seg[2] }
      @segments.each_cons(2) do |a, b|
        raise Unsupported, "sections at the addresses given overlap" if b[2] < a[2] + a[4]
      end
      @end = @segments.map { |seg| seg[2] + seg[4] }.max
      @magic_align = loaded.map(&:align).max || 1
      loaded.each { |out| out.flags |= SHF_WRITE if out.flags & SHF_EXEC != 0 } if @o.magic == :N
    end

    # --oformat=binary: the output becomes what `objcopy -O binary` makes of it: the sections that are loaded and have bytes,
    # each as far from the first as their load addresses are
    def flatten_output
      return unless File.file?(@o.out)
      file = File.binread(@o.out)
      phoff, shoff = file.byteslice(32, 16).unpack("Q<Q<")
      phnum = file.byteslice(56, 2).unpack1("v")
      shnum = file.byteslice(60, 2).unpack1("v")
      loads = []
      phnum.times do |i|
        type, _, offset, _, paddr, filesz = file.byteslice(phoff + 56 * i, 40).unpack("VVQ<Q<Q<Q<")
        loads << [offset, paddr, filesz] if type == 1
      end
      parts = []
      shnum.times do |i|
        _, type, flags, addr, offset, size = file.byteslice(shoff + 64 * i, 40).unpack("VVQ<Q<Q<Q<")
        next if flags & SHF_ALLOC == 0 || type == SHT_NOBITS || size == 0
        load = loads.find { |from, _, filesz| offset >= from && offset + size <= from + filesz }
        parts << [load.nil? ? addr : load[1] + offset - load[0], offset, size]
      end
      low = parts.map(&:first).min || 0
      high = parts.map { |at, _, size| at + size }.max || 0
      raise Unsupported, "--oformat=binary: the sections are #{high - low} bytes apart" if high - low > 1 << 30
      image = "\0".b * (high - low)
      parts.each { |at, offset, size| image[at - low, size] = file.byteslice(offset, size) }
      File.binwrite(@o.out, image)
    end
  end
end
