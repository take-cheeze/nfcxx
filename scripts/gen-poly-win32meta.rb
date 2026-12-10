#!/usr/bin/env ruby
# Generate the Win32 API table of lib/poly/nfcpoly_win32_meta.h (integer constants and enum members, exported functions with
# their parameter types) from Microsoft's win32metadata: Windows.Win32.winmd of the NuGet package
# Microsoft.Windows.SDK.Win32Metadata, an ECMA-335 (.NET CLI metadata) file. scripts/setup-poly-win32meta.sh downloads the pinned
# package and runs this script.
#   gen-poly-win32meta.rb WINMD VERSION OUT.c     (stdlib only; the output depends only on the two inputs)
#   gen-poly-win32meta.rb --stats WINMD           what did not map cleanly, as counts (to stdout)
# The reader below is a minimal ECMA-335 reader (Partition II, 24 and 22: PE/COFF -> CLI header -> metadata root -> the #~ tables,
# #Strings, #Blob and #GUID heaps; coded indexes; II.23.2 signature blobs), enough for the tables this generator needs.
# Mapping (see the header for the C side):
#   functions  static methods with an ImplMap row (P/Invoke) of the Apis classes, one per namespace: the DLL is the ModuleRef of the
#              ImplMap, SetLastError its SupportsLastError flag (0x40), cdecl its calling convention (0x200); the architectures come
#              from SupportedArchitectureAttribute (X86=1, X64=2, Arm64=4), all three without it. The name is the method's name (the
#              C name; 4 functions are imported under another name or an ordinal: RtlGenRandom is SystemFunction036). Methods whose
#              "DLL" is FORCEINLINE (inline functions of the SDK headers) are left out. Per-architecture methods with the same data
#              become one entry; the same name with other data on overlapping architectures keeps the first in (DLL, parameter
#              types) order (GetDeviceID of DSOUND.dll and of tbs.dll: DSOUND.dll's).
#   constants  static literal fields with a Constant row on the Apis classes, and the members of enums, by their C names, except
#              the members of enums marked ScopedEnumAttribute (C++ enum classes: their members are not C names); integer-valued
#              only (also when the field's type is a typedef struct such as HRESULT or HWND); and three Apis fields that carry their
#              value in a ConstantAttribute string (SRWLOCK_INIT, ...: integer text only). When one name has several values, the
#              value that holds on x64 wins (enums declared per architecture: WHV_REGISTER_NAME), then an Apis constant over an enum
#              member, then the namespace that sorts first (strcmp), then the smallest value; --stats lists these conflicts.
#   types      primitive element types as themselves; pointers, by-refs, arrays, function pointers (delegates and fnptr), COM
#              interfaces and handles (NativeTypedef structs wrapping a pointer) -> PTR; PSTR/PCSTR -> PSTR; PWSTR/PCWSTR -> PWSTR;
#              BOOL, BOOLEAN; typedef structs wrapping an nint are opaque pointers in C (HPCON, PTP_POOL, HIMAGELIST: the metadata
#              writes a pointer to an undefined struct as nint) -> PTR, except LPARAM, LRESULT and SHANDLE_PTR -> ISIZE; other
#              typedef structs wrapping an integer -> that integer (nuint -> USIZE: WPARAM, SOCKET); enums -> their underlying type;
#              other structs and unions by value (and System.Guid) -> STRUCT.
module W32Meta
  # A minimal ECMA-335 metadata reader.
  class Winmd
    TABLES = {
      0x00 => [:Module, [[:u2, :Generation], [:str, :Name], [:guid, :Mvid], [:guid, :EncId], [:guid, :EncBaseId]]],
      0x01 => [:TypeRef, [[:ResolutionScope, :ResolutionScope], [:str, :Name], [:str, :Namespace]]],
      0x02 => [:TypeDef, [[:u4, :Flags], [:str, :Name], [:str, :Namespace], [:TypeDefOrRef, :Extends], [:Field, :FieldList], [:MethodDef, :MethodList]]],
      0x03 => [:FieldPtr, [[:Field, :Field]]],
      0x04 => [:Field, [[:u2, :Flags], [:str, :Name], [:blob, :Signature]]],
      0x05 => [:MethodPtr, [[:MethodDef, :Method]]],
      0x06 => [:MethodDef, [[:u4, :RVA], [:u2, :ImplFlags], [:u2, :Flags], [:str, :Name], [:blob, :Signature], [:Param, :ParamList]]],
      0x07 => [:ParamPtr, [[:Param, :Param]]],
      0x08 => [:Param, [[:u2, :Flags], [:u2, :Sequence], [:str, :Name]]],
      0x09 => [:InterfaceImpl, [[:TypeDef, :Class], [:TypeDefOrRef, :Interface]]],
      0x0A => [:MemberRef, [[:MemberRefParent, :Class], [:str, :Name], [:blob, :Signature]]],
      0x0B => [:Constant, [[:u1, :Type], [:u1, :Pad], [:HasConstant, :Parent], [:blob, :Value]]],
      0x0C => [:CustomAttribute, [[:HasCustomAttribute, :Parent], [:CustomAttributeType, :Type], [:blob, :Value]]],
      0x0D => [:FieldMarshal, [[:HasFieldMarshal, :Parent], [:blob, :NativeType]]],
      0x0E => [:DeclSecurity, [[:u2, :Action], [:HasDeclSecurity, :Parent], [:blob, :PermissionSet]]],
      0x0F => [:ClassLayout, [[:u2, :PackingSize], [:u4, :ClassSize], [:TypeDef, :Parent]]],
      0x10 => [:FieldLayout, [[:u4, :Offset], [:Field, :Field]]],
      0x11 => [:StandAloneSig, [[:blob, :Signature]]],
      0x12 => [:EventMap, [[:TypeDef, :Parent], [:Event, :EventList]]],
      0x13 => [:EventPtr, [[:Event, :Event]]],
      0x14 => [:Event, [[:u2, :EventFlags], [:str, :Name], [:TypeDefOrRef, :EventType]]],
      0x15 => [:PropertyMap, [[:TypeDef, :Parent], [:Property, :PropertyList]]],
      0x16 => [:PropertyPtr, [[:Property, :Property]]],
      0x17 => [:Property, [[:u2, :Flags], [:str, :Name], [:blob, :Type]]],
      0x18 => [:MethodSemantics, [[:u2, :Semantics], [:MethodDef, :Method], [:HasSemantics, :Association]]],
      0x19 => [:MethodImpl, [[:TypeDef, :Class], [:MethodDefOrRef, :MethodBody], [:MethodDefOrRef, :MethodDeclaration]]],
      0x1A => [:ModuleRef, [[:str, :Name]]],
      0x1B => [:TypeSpec, [[:blob, :Signature]]],
      0x1C => [:ImplMap, [[:u2, :MappingFlags], [:MemberForwarded, :MemberForwarded], [:str, :ImportName], [:ModuleRef, :ImportScope]]],
      0x1D => [:FieldRVA, [[:u4, :RVA], [:Field, :Field]]],
      0x1E => [:EncLog, [[:u4, :Token], [:u4, :FuncCode]]],
      0x1F => [:EncMap, [[:u4, :Token]]],
      0x20 => [:Assembly, [[:u4, :HashAlgId], [:u2, :Major], [:u2, :Minor], [:u2, :Build], [:u2, :Revision], [:u4, :Flags], [:blob, :PublicKey], [:str, :Name], [:str, :Culture]]],
      0x21 => [:AssemblyProcessor, [[:u4, :Processor]]],
      0x22 => [:AssemblyOS, [[:u4, :Platform], [:u4, :Major], [:u4, :Minor]]],
      0x23 => [:AssemblyRef, [[:u2, :Major], [:u2, :Minor], [:u2, :Build], [:u2, :Revision], [:u4, :Flags], [:blob, :PublicKeyOrToken], [:str, :Name], [:str, :Culture], [:blob, :HashValue]]],
      0x24 => [:AssemblyRefProcessor, [[:u4, :Processor], [:AssemblyRef, :AssemblyRef]]],
      0x25 => [:AssemblyRefOS, [[:u4, :Platform], [:u4, :Major], [:u4, :Minor], [:AssemblyRef, :AssemblyRef]]],
      0x26 => [:File, [[:u4, :Flags], [:str, :Name], [:blob, :HashValue]]],
      0x27 => [:ExportedType, [[:u4, :Flags], [:u4, :TypeDefId], [:str, :Name], [:str, :Namespace], [:Implementation, :Implementation]]],
      0x28 => [:ManifestResource, [[:u4, :Offset], [:u4, :Flags], [:str, :Name], [:Implementation, :Implementation]]],
      0x29 => [:NestedClass, [[:TypeDef, :NestedClass], [:TypeDef, :EnclosingClass]]],
      0x2A => [:GenericParam, [[:u2, :Number], [:u2, :Flags], [:TypeOrMethodDef, :Owner], [:str, :Name]]],
      0x2B => [:MethodSpec, [[:MethodDefOrRef, :Method], [:blob, :Instantiation]]],
      0x2C => [:GenericParamConstraint, [[:GenericParam, :Owner], [:TypeDefOrRef, :Constraint]]],
    }.freeze
    TABLE_IDS = TABLES.to_h { |id, (name, _)| [name, id] }.freeze
    # coded indexes (II.24.2.6): tag bits and the tables in tag order (nil: unused tag)
    CODED = {
      TypeDefOrRef: [2, %i[TypeDef TypeRef TypeSpec]],
      HasConstant: [2, %i[Field Param Property]],
      HasCustomAttribute: [5, %i[MethodDef Field TypeRef TypeDef Param InterfaceImpl MemberRef Module DeclSecurity Property Event
                                 StandAloneSig ModuleRef TypeSpec Assembly AssemblyRef File ExportedType ManifestResource GenericParam
                                 GenericParamConstraint MethodSpec]],
      HasFieldMarshal: [1, %i[Field Param]],
      HasDeclSecurity: [2, %i[TypeDef MethodDef Assembly]],
      MemberRefParent: [3, %i[TypeDef TypeRef ModuleRef MethodDef TypeSpec]],
      HasSemantics: [1, %i[Event Property]],
      MethodDefOrRef: [1, %i[MethodDef MemberRef]],
      MemberForwarded: [1, %i[Field MethodDef]],
      Implementation: [2, %i[File AssemblyRef ExportedType]],
      CustomAttributeType: [3, [nil, nil, :MethodDef, :MemberRef, nil]],
      ResolutionScope: [2, %i[Module ModuleRef AssemblyRef TypeRef]],
      TypeOrMethodDef: [1, %i[TypeDef MethodDef]],
    }.freeze

    Row = Struct.new(:table, :index, :cols) do
      def [](k) = cols.fetch(k)
    end

    attr_reader :rows

    def initialize(path)
      @d = File.binread(path).freeze
      parse_pe
      parse_metadata
      @str_cache = {}
    end

    def u2(o) = @d.unpack1("v", offset: o)
    def u4(o) = @d.unpack1("V", offset: o)

    def fail!(msg) = raise(ArgumentError, "winmd: #{msg}")

    def parse_pe
      fail!("not a PE file (no MZ)") unless @d.byteslice(0, 2) == "MZ"
      pe = u4(0x3c)
      fail!("not a PE file (no PE signature)") unless @d.byteslice(pe, 4) == "PE\0\0"
      coff = pe + 4
      nsec = u2(coff + 2)
      optsize = u2(coff + 16)
      opt = coff + 20
      magic = u2(opt)
      dd = case magic
           when 0x10b then opt + 96
           when 0x20b then opt + 112
           else fail!(format("unknown optional header magic 0x%x", magic))
           end
      cli_rva = u4(dd + 14 * 8)
      fail!("no CLI header") if cli_rva == 0
      @sections = (0...nsec).map do |i|
        s = opt + optsize + i * 40
        { va: u4(s + 12), vsize: u4(s + 8), raw: u4(s + 20), rawsize: u4(s + 16) }
      end
      cli = rva(cli_rva)
      @md = rva(u4(cli + 8))
    end

    def rva(r)
      @sections.each do |s|
        size = [s[:vsize], s[:rawsize]].max
        return s[:raw] + (r - s[:va]) if r >= s[:va] && r < s[:va] + size
      end
      fail!(format("RVA 0x%x is in no section", r))
    end

    def parse_metadata
      fail!("bad metadata signature") unless u4(@md) == 0x424A5342
      vlen = u4(@md + 12)
      p = @md + 16 + vlen + 2
      nstreams = u2(p)
      p += 2
      @streams = {}
      nstreams.times do
        off = u4(p)
        size = u4(p + 4)
        name_end = @d.index("\0", p + 8)
        name = @d.byteslice(p + 8, name_end - p - 8)
        @streams[name] = [@md + off, size]
        p = (name_end + 1 + 3) & ~3
      end
      tilde = @streams["#~"] || fail!("no #~ stream (uncompressed #- metadata is not supported)")
      @strings = @streams.fetch("#Strings")[0]
      @blob = @streams.fetch("#Blob")[0]
      @guid = (@streams["#GUID"] || [0])[0]
      t = tilde[0]
      heap = @d.getbyte(t + 6)
      @str_size = heap & 1 != 0 ? 4 : 2
      @guid_size = heap & 2 != 0 ? 4 : 2
      @blob_size = heap & 4 != 0 ? 4 : 2
      valid = @d.unpack1("Q<", offset: t + 8)
      p = t + 24
      @nrows = Hash.new(0)
      present = (0..63).select { |i| valid[i] == 1 }
      present.each do |i|
        fail!(format("unknown table 0x%02x", i)) unless TABLES[i]
        @nrows[TABLES[i][0]] = u4(p)
        p += 4
      end
      @layout = {}
      present.each do |i|
        name, cols = TABLES[i]
        fmt = +""
        cols.each { |kind, _| fmt << (col_size(kind) == 4 ? "V" : col_size(kind) == 2 ? "v" : "C") }
        rowsize = cols.sum { |kind, _| col_size(kind) }
        @layout[name] = [p, rowsize, fmt, cols]
        p += rowsize * @nrows[name]
      end
      @rows = {}
    end

    def col_size(kind)
      case kind
      when :u1 then 1
      when :u2 then 2
      when :u4 then 4
      when :str then @str_size
      when :guid then @guid_size
      when :blob then @blob_size
      else
        if CODED[kind]
          bits, tabs = CODED[kind]
          max = tabs.compact.map { |tb| @nrows[tb] }.max
          max < (1 << (16 - bits)) ? 2 : 4
        elsif TABLE_IDS[kind]
          @nrows[kind] < 0x10000 ? 2 : 4
        else
          fail!("unknown column kind #{kind}")
        end
      end
    end

    def count(table) = @nrows[table]

    # All rows of a table, 1-based (index 0 is nil), each a Row with decoded columns: heaps as offsets, simple indexes as row
    # numbers, coded indexes as [table, row].
    def table(name)
      @rows[name] ||= begin
        n = @nrows[name]
        if n == 0
          [nil]
        else
          start, rowsize, fmt, cols = @layout.fetch(name)
          flat = @d.byteslice(start, rowsize * n).unpack(fmt * n)
          nc = cols.size
          out = [nil]
          n.times do |r|
            h = {}
            cols.each_with_index do |(kind, cname), c|
              v = flat[r * nc + c]
              h[cname] = if CODED[kind]
                           bits, tabs = CODED[kind]
                           [tabs[v & ((1 << bits) - 1)], v >> bits]
                         else
                           v
                         end
            end
            out << Row.new(name, r + 1, h)
          end
          out
        end
      end
    end

    def str(off)
      @str_cache[off] ||= begin
        e = @d.index("\0", @strings + off)
        @d.byteslice(@strings + off, e - @strings - off).force_encoding(Encoding::UTF_8)
      end
    end

    # the bytes of a blob (II.24.2.4)
    def blob(off)
      p = @blob + off
      b = @d.getbyte(p)
      if b & 0x80 == 0
        len = b
        p += 1
      elsif b & 0xC0 == 0x80
        len = ((b & 0x3f) << 8) | @d.getbyte(p + 1)
        p += 2
      else
        len = ((b & 0x1f) << 24) | (@d.getbyte(p + 1) << 16) | (@d.getbyte(p + 2) << 8) | @d.getbyte(p + 3)
        p += 4
      end
      @d.byteslice(p, len)
    end

    # the members of a list column (FieldList, MethodList, ParamList): rows [start, next row's start)
    def list_range(table, idx, col, target)
      rows = self.table(table)
      first = rows[idx][col]
      last = idx + 1 < rows.size ? rows[idx + 1][col] : @nrows[target] + 1
      (first...last)
    end
  end

  # A cursor over a signature blob (II.23.2).
  class Sig
    attr_reader :pos

    def initialize(bytes)
      @b = bytes
      @pos = 0
    end

    def byte
      v = @b.getbyte(@pos) or raise ArgumentError, "signature truncated"
      @pos += 1
      v
    end

    def peek = @b.getbyte(@pos)

    def uint
      b = byte
      return b if b & 0x80 == 0
      return ((b & 0x3f) << 8) | byte if b & 0xC0 == 0x80
      ((b & 0x1f) << 24) | (byte << 16) | (byte << 8) | byte
    end

    def type_def_or_ref
      v = uint
      [%i[TypeDef TypeRef TypeSpec][v & 3], v >> 2]
    end

    # a Type (II.23.2.12) as a nested array: [:prim, et] | [:ptr, t] | [:byref, t] | [:valuetype, tok] | [:class, tok] | ...
    def type
      et = byte
      case et
      when 0x01..0x0e, 0x16, 0x18, 0x19, 0x1c then [:prim, et]
      when 0x0f then [:ptr, type]
      when 0x10 then [:byref, type]
      when 0x11 then [:valuetype, type_def_or_ref]
      when 0x12 then [:class, type_def_or_ref]
      when 0x13, 0x1e then [:var, uint]
      when 0x14
        t = type
        rank = uint
        nsizes = uint
        sizes = Array.new(nsizes) { uint }
        nlo = uint
        Array.new(nlo) { uint }
        [:array, t, rank, sizes]
      when 0x15
        g = type
        n = uint
        [:generic, g, Array.new(n) { type }]
      when 0x1b then [:fnptr, method_sig]
      when 0x1d then [:szarray, type]
      when 0x1f, 0x20
        type_def_or_ref
        type # custom modifiers are ignored: they do not change the C type's size
      when 0x45 then type
      else raise ArgumentError, format("unknown element type 0x%02x", et)
      end
    end

    # MethodDefSig / MethodRefSig (II.23.2.1-2): { conv:, ret:, params: [types], vararg_extra: n }
    def method_sig
      conv = byte
      byte_gen = conv & 0x10 != 0 ? uint : 0
      n = uint
      ret = type
      params = []
      extra = 0
      n.times do
        if peek == 0x41 # SENTINEL: the rest are vararg arguments of a call site
          byte
          extra += 1
        end
        params << type
      end
      { conv: conv, generic: byte_gen, ret: ret, params: params }
    end
  end

  T = %w[VOID I8 U8 I16 U16 I32 U32 I64 U64 ISIZE USIZE PTR PSTR PWSTR BOOL BOOLEAN F32 F64 STRUCT OTHER]
       .each_with_index.to_h.freeze
  PRIM = {
    0x01 => "VOID", 0x02 => "U8", 0x03 => "U16", 0x04 => "I8", 0x05 => "U8", 0x06 => "I16", 0x07 => "U16", 0x08 => "I32",
    0x09 => "U32", 0x0a => "I64", 0x0b => "U64", 0x0c => "F32", 0x0d => "F64", 0x0e => "PTR", 0x16 => "OTHER", 0x18 => "ISIZE",
    0x19 => "USIZE", 0x1c => "PTR",
  }.freeze

  class Gen
    attr_reader :stats

    # the typedefs wrapping an nint that are integers (LONG_PTR) in C; every other one is an opaque pointer
    INTPTR_TYPEDEFS = %w[LPARAM LRESULT SHANDLE_PTR].freeze

    def initialize(path)
      @m = Winmd.new(path)
      @stats = Hash.new(0)
      @notes = Hash.new { |h, k| h[k] = [] }
      index_types
      index_attributes
    end

    def note(key, what)
      @stats[key] += 1
      @notes[key] << what if @notes[key].size < (ENV["W32META_NOTES"] || 8).to_i
    end

    def index_types
      td = @m.table(:TypeDef)
      @enclosing = {}
      @m.table(:NestedClass).drop(1).each { |r| @enclosing[r[:NestedClass]] = r[:EnclosingClass] }
      @typedef_by_name = {}
      (1...td.size).each do |i|
        next if @enclosing[i]
        @typedef_by_name[[@m.str(td[i][:Namespace]), @m.str(td[i][:Name])]] ||= i
      end
      @nested_by_name = {}
      @enclosing.each { |n, e| @nested_by_name[[e, @m.str(td[n][:Name])]] = n }
      # the owner TypeDef of each field and method
      @field_owner = []
      @method_owner = []
      (1...td.size).each do |i|
        @m.list_range(:TypeDef, i, :FieldList, :Field).each { |f| @field_owner[f] = i }
        @m.list_range(:TypeDef, i, :MethodList, :MethodDef).each { |f| @method_owner[f] = i }
      end
    end

    # the name of an attribute's type ("NativeTypedefAttribute") from a CustomAttributeType coded index
    def attr_type_name(ctor)
      tab, idx = ctor
      case tab
      when :MemberRef
        ptab, pidx = @m.table(:MemberRef)[idx][:Class]
        case ptab
        when :TypeRef then @m.str(@m.table(:TypeRef)[pidx][:Name])
        when :TypeDef then @m.str(@m.table(:TypeDef)[pidx][:Name])
        else "?"
        end
      when :MethodDef then @m.str(@m.table(:TypeDef)[@method_owner[idx]][:Name])
      else "?"
      end
    end

    def index_attributes
      @attrs = Hash.new { |h, k| h[k] = [] } # [table, row] => [[name, blob]]
      @m.table(:CustomAttribute).drop(1).each do |r|
        @attrs[r[:Parent]] << [attr_type_name(r[:Type]), r[:Value]]
      end
    end

    def attr(parent, name) = @attrs.fetch(parent, []).find { |n, _| n == name }

    # the TypeDef row a TypeDefOrRef token resolves to, or [ns, name] of an external type
    def resolve(tok)
      tab, idx = tok
      case tab
      when :TypeDef then idx
      when :TypeRef
        r = @m.table(:TypeRef)[idx]
        ns = @m.str(r[:Namespace])
        name = @m.str(r[:Name])
        stab, sidx = r[:ResolutionScope]
        if stab == :TypeRef
          outer = resolve([:TypeRef, sidx])
          return outer.is_a?(Integer) ? (@nested_by_name[[outer, name]] || [ns, name]) : [ns, name]
        end
        @typedef_by_name[[ns, name]] || [ns, name]
      else
        [:typespec, idx]
      end
    end

    def fq(i)
      r = @m.table(:TypeDef)[i]
      "#{@m.str(r[:Namespace])}.#{@m.str(r[:Name])}"
    end

    def extends_name(i)
      tok = @m.table(:TypeDef)[i][:Extends]
      return nil if tok[1] == 0
      t = resolve(tok)
      t.is_a?(Integer) ? fq(t) : t.join(".")
    end

    def instance_fields(i)
      @m.list_range(:TypeDef, i, :FieldList, :Field).reject { |f| @m.table(:Field)[f][:Flags] & 0x10 != 0 }
    end

    def field_type(f) = Sig.new(@m.blob(@m.table(:Field)[f][:Signature])).tap { |s| s.byte }.type

    # the C type class of a TypeDef used by value
    def classify_def(i, ctx)
      @class_cache ||= {}
      return @class_cache[i] if @class_cache.key?(i)
      @class_cache[i] = "OTHER" # recursion guard
      td = @m.table(:TypeDef)[i]
      name = @m.str(td[:Name])
      ext = extends_name(i)
      res =
        if td[:Flags] & 0x20 != 0 then "PTR" # interface: a COM interface pointer
        elsif ext == "System.Enum"
          f = instance_fields(i).first
          f ? classify(field_type(f), ctx) : "I32"
        elsif ext == "System.MulticastDelegate" then "PTR"
        elsif ext == "System.ValueType"
          case name
          when "PSTR", "PCSTR" then "PSTR"
          when "PWSTR", "PCWSTR" then "PWSTR"
          when "BOOL" then "BOOL"
          when "BOOLEAN" then "BOOLEAN"
          else
            if attr([:TypeDef, i], "NativeTypedefAttribute") || attr([:TypeDef, i], "MetadataTypedefAttribute")
              fs = instance_fields(i)
              if fs.size == 1
                ft = field_type(fs[0])
                if ft == [:prim, 0x18] && !INTPTR_TYPEDEFS.include?(name)
                  # the metadata declares a typedef of a pointer to an opaque struct (DECLARE_HANDLE-like: HPCON, PTP_POOL,
                  # HIMAGELIST, HTREEITEM, ...) as a struct wrapping nint; in C it is a pointer
                  note(:opaque_pointer_typedef_as_nint, name)
                  "PTR"
                else
                  classify(ft, ctx) # handles (HWND, HANDLE, ...) wrap a void*: PTR
                end
              else
                note(:typedef_not_one_field, name)
                "STRUCT"
              end
            else
              "STRUCT"
            end
          end
        else
          note(:unknown_base, "#{name} : #{ext}")
          "OTHER"
        end
      @class_cache[i] = res
    end

    def classify(t, ctx)
      case t[0]
      when :prim
        note(:managed_bool, ctx) if t[1] == 0x02
        note(:managed_string, ctx) if t[1] == 0x0e
        note(:managed_object, ctx) if t[1] == 0x1c
        PRIM.fetch(t[1]) { note(:unknown_prim, ctx); "OTHER" }
      when :ptr, :byref, :szarray, :array, :fnptr then "PTR"
      when :valuetype, :class
        r = resolve(t[1])
        if r.is_a?(Integer)
          c = classify_def(r, ctx)
          # a class (not a value type) used by value is a reference: a pointer
          t[0] == :class && c != "PTR" ? (note(:class_by_value, ctx); "PTR") : c
        elsif r == %w[System Guid]
          "STRUCT"
        else
          note(:external_type, "#{ctx}: #{r.join(".")}")
          t[0] == :class ? "PTR" : "OTHER"
        end
      else
        note(:other_type, "#{ctx}: #{t[0]}")
        "OTHER"
      end
    end

    # the architectures (NFCPOLY_W32_ARCH_* bits) of a member from SupportedArchitectureAttribute
    def arch_bits(parent)
      a = attr(parent, "SupportedArchitectureAttribute")
      return 0x70 unless a
      b = @m.blob(a[1])
      raise ArgumentError, "bad custom attribute blob" unless b.unpack1("v") == 1
      v = b.unpack1("l<", offset: 2)
      bits = 0
      bits |= 0x10 if v & 1 != 0
      bits |= 0x20 if v & 2 != 0
      bits |= 0x40 if v & 4 != 0
      bits
    end

    def functions
      fns = []
      md = @m.table(:MethodDef)
      td = @m.table(:TypeDef)
      mods = @m.table(:ModuleRef)
      @m.table(:ImplMap).drop(1).each do |im|
        tab, idx = im[:MemberForwarded]
        next unless tab == :MethodDef
        owner = @method_owner[idx]
        oname = @m.str(td[owner][:Name])
        unless oname == "Apis"
          note(:pinvoke_not_in_apis, "#{fq(owner)}.#{@m.str(md[idx][:Name])}")
          next
        end
        name = @m.str(md[idx][:Name])
        imp = @m.str(im[:ImportName])
        note(:import_name_differs, "#{name} -> #{imp}") if !imp.empty? && imp != name
        sig = Sig.new(@m.blob(md[idx][:Signature])).method_sig
        ctx = "#{name}"
        note(:vararg, name) if sig[:conv] & 0x0f == 5
        note(:generic_method, name) if sig[:conv] & 0x10 != 0
        params = sig[:params].map { |p| classify(p, ctx) }
        ret = classify(sig[:ret], ctx + " (result)")
        if params.size > 255
          note(:too_many_params, name)
          next
        end
        flags = 0
        mf = im[:MappingFlags]
        flags |= 0x01 if mf & 0x40 != 0
        cc = mf & 0x0700
        case cc
        when 0x0200 then flags |= 0x02
        when 0x0100, 0x0300 then nil
        else note(:callconv_other, format("%s 0x%x", name, cc))
        end
        flags |= arch_bits([:MethodDef, idx])
        dll = @m.str(mods[im[:ImportScope]][:Name])
        if dll == "FORCEINLINE" # an inline function of the SDK's headers (GetCurrentProcessToken, ...): no DLL exports it
          note(:fn_skipped_forceinline, name)
          next
        end
        fns << [name, dll, params, ret, flags, @m.str(td[owner][:Namespace])]
      end
      with_map = @m.table(:ImplMap).drop(1).map { |im| im[:MemberForwarded] }.select { |t, _| t == :MethodDef }.map(&:last).to_h { |i| [i, true] }
      (1...md.size).each do |i|
        next if with_map[i] || @m.str(td[@method_owner[i]][:Name]) != "Apis"
        note(:apis_method_without_implmap, @m.str(md[i][:Name]))
      end
      # merge: the same function in several namespaces with the same signature and architectures is one entry
      seen = {}
      out = []
      fns.sort_by { |n, d, p, r, f, ns| [n, d, p, r, f, ns] }.each do |n, d, p, r, f, ns|
        key = [n, d, p, r, f]
        if seen[key]
          note(:fn_duplicate_merged, "#{n} (#{ns})")
          next
        end
        seen[key] = true
        out << [n, d, p, r, f]
      end
      # entries that differ only in their architectures (the metadata has one method per architecture when a type used in the
      # signature differs) become one entry with the union of the architectures
      merged = {}
      out.each do |n, d, p, r, f|
        key = [n, d, p, r, f & ~0x70]
        if merged[key]
          note(:fn_arch_variants_merged, n)
          merged[key][4] |= f & 0x70
        else
          merged[key] = [n, d, p, r, f]
        end
      end
      out = merged.values
      # the same name and overlapping architectures with different data: the first in (dll, params, ...) order keeps the
      # architectures it has; the later ones keep the architectures left over, or are dropped
      by_name = out.group_by(&:first)
      final = []
      by_name.keys.sort.each do |n|
        list = by_name[n]
        taken = 0
        list.each do |e|
          if e[4] & 0x70 & taken != 0
            note(:fn_conflict_dropped, "#{n} #{e[1]}")
            left = e[4] & 0x70 & ~taken
            next if left == 0
            e = e.dup
            e[4] = (e[4] & ~0x70) | left
          end
          taken |= e[4] & 0x70
          final << e
        end
      end
      @stats[:fn_names_with_arch_variants] = final.group_by(&:first).count { |_, l| l.size > 1 }
      final
    end

    # an integer Constant row's value (bit pattern as a signed 64-bit), or nil
    def const_value(c)
      v = @m.blob(c[:Value])
      case c[:Type]
      when 0x02, 0x05 then v.unpack1("C")
      when 0x04 then v.unpack1("c")
      when 0x03, 0x07 then v.unpack1("v")
      when 0x06 then v.unpack1("s<")
      when 0x08 then v.unpack1("l<")
      when 0x09 then v.unpack1("V")
      when 0x0a, 0x0b then v.unpack1("q<")
      end
    end

    CONST_KIND = { 0x0c => :float, 0x0d => :float, 0x0e => :string, 0x12 => :null_class }.freeze

    def constants
      td = @m.table(:TypeDef)
      fl = @m.table(:Field)
      byname = Hash.new { |h, k| h[k] = [] }
      @m.table(:Constant).drop(1).each do |c|
        tab, idx = c[:Parent]
        next unless tab == :Field
        owner = @field_owner[idx]
        f = fl[idx]
        name = @m.str(f[:Name])
        next unless f[:Flags] & 0x50 == 0x50 # static literal
        oname = @m.str(td[owner][:Name])
        is_enum = extends_name(owner) == "System.Enum"
        next unless is_enum || oname == "Apis"
        if is_enum && attr([:TypeDef, owner], "ScopedEnumAttribute")
          note(:const_skipped_scoped_enum_member, "#{oname}.#{name}")
          next
        end
        v = const_value(c)
        if v.nil?
          note(:"const_skipped_#{CONST_KIND.fetch(c[:Type], :other)}", name)
          next
        end
        arch = arch_bits([:Field, idx]) & arch_bits([:TypeDef, owner])
        note(:const_arch_specific, "#{oname}.#{name}") if arch != 0x70
        byname[name] << [arch & 0x20 != 0 ? 0 : 1, is_enum ? 1 : 0, @m.str(td[owner][:Namespace]), v, oname]
      end
      # constants stored as attributes instead of Constant rows (typedef-struct-typed fields such as INVALID_HANDLE_VALUE)
      fl.each_with_index do |f, idx|
        next if idx == 0 || f.nil?
        next unless f[:Flags] & 0x10 != 0
        owner = @field_owner[idx]
        next unless @m.str(td[owner][:Name]) == "Apis"
        a = attr([:Field, idx], "ConstantAttribute")
        next unless a
        name = @m.str(f[:Name])
        b = @m.blob(a[1])
        s = Sig.new(b.byteslice(2, b.bytesize - 2))
        len = b.getbyte(2) == 0xff ? nil : s.uint
        text = len ? b.byteslice(2 + s.pos, len).force_encoding(Encoding::UTF_8) : nil
        if text&.match?(/\A-?(?:0x[0-9a-fA-F]+|[0-9]+)\z/)
          v = Integer(text)
          v -= 1 << 64 if v >= 1 << 63
          if v < -(1 << 63) || v >= (1 << 64)
            note(:const_attr_out_of_range, name)
            next
          end
          note(:const_from_attribute, "#{name}=#{text}")
          byname[name] << [0, 0, @m.str(td[owner][:Namespace]), v, "Apis"]
        else
          note(:const_attr_not_integer, "#{name}=#{text.inspect}")
        end
      end
      out = []
      byname.keys.sort.each do |n|
        list = byname[n]
        vals = list.map { |e| e[3] }.uniq
        if vals.size > 1
          note(:const_conflict, "#{n}: #{list.map { |a, k, ns, v, o| "#{ns}.#{o}=#{v}#{a == 1 ? " (not x64)" : ""}" }.sort.join(" ")}")
        end
        pick = list.min_by { |a, k, ns, v, _| [a, k, ns, v] }
        out << [n, pick[3]]
      end
      out
    end

    def c_int(v)
      return "(-9223372036854775807LL-1)" if v == -(1 << 63)
      v.to_s
    end

    def emit(version)
      consts = constants
      fns = functions
      params = []
      fnrows = fns.map do |n, d, p, r, f|
        at = params.size
        params.concat(p)
        [n, d, at, p.size, r, f]
      end
      @stats[:consts] = consts.size
      @stats[:fns] = fnrows.size
      @stats[:params] = params.size
      o = +""
      o << "/* Generated by scripts/gen-poly-win32meta.rb from Windows.Win32.winmd of Microsoft.Windows.SDK.Win32Metadata #{version}.\n"
      o << " * Do not edit: scripts/setup-poly-win32meta.sh regenerates it. Declarations: lib/poly/nfcpoly_win32_meta.h. */\n"
      o << "#include \"nfcpoly_win32_meta.h\"\n" # compile with -I lib/poly: the header checks the definitions
      o << "const char nfcpoly_w32_version[] = \"#{version}\";\n"
      o << "const unsigned int nfcpoly_w32_nconsts = #{consts.size};\n"
      o << "const unsigned int nfcpoly_w32_nfns = #{fnrows.size};\n"
      o << "const struct nfcpoly_w32_const nfcpoly_w32_consts[] = {\n"
      consts.each { |n, v| o << "{\"#{n}\",#{c_int(v)}},\n" }
      o << "};\n"
      dlls = fnrows.map { |r| r[1] }.uniq.sort
      dlls.each_with_index { |d, i| o << "static const char d#{i}[] = \"#{d}\";\n" }
      dll_ix = dlls.each_with_index.to_h
      o << "const struct nfcpoly_w32_fn nfcpoly_w32_fns[] = {\n"
      fnrows.each { |n, d, at, np, r, f| o << "{\"#{n}\",d#{dll_ix[d]},#{at},#{np},#{T.fetch(r)},#{f}},\n" }
      o << "};\n"
      o << "const unsigned char nfcpoly_w32_params[] = {\n"
      params.each_slice(40) { |s| o << s.map { |t| T.fetch(t) }.join(",") << ",\n" }
      o << "0};\n" # one extra element, so that the array is never empty
      o
    end

    def report(io)
      @stats.keys.sort.each do |k|
        io.puts "#{k}: #{@stats[k]}"
        @notes[k].each { |n| io.puts "    #{n}" }
      end
    end
  end
end

if __FILE__ == $PROGRAM_NAME
  if ARGV[0] == "--stats"
    g = W32Meta::Gen.new(ARGV[1])
    g.emit("stats")
    g.report($stdout)
    exit 0
  end
  unless ARGV.size == 3
    warn "usage: gen-poly-win32meta.rb WINMD VERSION OUT.c | --stats WINMD"
    exit 2
  end
  winmd, version, out = ARGV
  abort "gen-poly-win32meta: bad version '#{version}'" unless version.match?(/\A[0-9A-Za-z.\-]+\z/)
  g = W32Meta::Gen.new(winmd)
  text = g.emit(version)
  tmp = "#{out}.tmp"
  File.binwrite(tmp, text)
  File.rename(tmp, out)
  s = g.stats
  warn "gen-poly-win32meta: #{s[:consts]} constants, #{s[:fns]} functions, #{s[:params]} parameters -> #{out}"
end
