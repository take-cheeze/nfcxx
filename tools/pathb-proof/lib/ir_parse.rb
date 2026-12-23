# Parse Path B IR s-expressions into a structured Module.
require_relative "sexp"
require_relative "types"

module PathbProof
  module IRParse
    GlobalVar = Struct.new(:name, :ty, :size, :align, :is_static, :is_extern, :is_const, :annotations)
    FnDecl = Struct.new(:name, :demangled, :is_noexcept, :annotations)
    Param = Struct.new(:reg, :name, :ty, :is_nonnull)
    Slot = Struct.new(:name, :ty, :size, :align)
    Func = Struct.new(:name, :demangled, :ret_type, :params, :slots, :body, :annotations, :is_noexcept, :is_static, :is_weak)
    ModuleInfo = Struct.new(:source_name, :layout, :globals, :functions, :fn_decls)

    SKIP_FUNC_TAGS = %w[unchecked used noinline always-inline section sret eh-noexcept eh-pad eh-tables].freeze

    @demangle_cache = {}
    def self.demangle(name)
      return name unless name.start_with?("_Z")
      cached = @demangle_cache[name]
      return cached if cached
      res = demangle_uncached(name)
      @demangle_cache[name] = res
      res
    end

    def self.demangle_uncached(name)

      rest = name[2..]
      if rest.start_with?("N")
        rest = rest[1..]
        rest = rest[1..] while !rest.empty? && "KVR".include?(rest[0])
        parts = []
        while !rest.empty? && !rest.start_with?("E")
          if rest[0] == "I"
            depth = 1
            idx = 1
            while idx < rest.length && depth > 0
              if rest[idx] == "I" || rest[idx] == "N"
                depth += 1
              elsif rest[idx] == "E"
                depth -= 1
              end
              idx += 1
            end
            rest = rest[idx..] || ""
            next
          end
          m = /\A(\d+)/.match(rest)
          unless m
            if rest.start_with?("C1") || rest.start_with?("C2")
              parts << parts[-1] unless parts.empty?
              rest = rest[2..]
              next
            elsif rest.start_with?("D0") || rest.start_with?("D1") || rest.start_with?("D2")
              parts << "~#{parts[-1]}" unless parts.empty?
              rest = rest[2..]
              next
            elsif rest.start_with?("ix")
              parts << "operator[]"
              rest = rest[2..]
              next
            end
            break
          end
          len = m[1].to_i
          start = m.end(0)
          parts << rest[start, len]
          rest = rest[(start + len)..] || ""
        end
        return parts.join("::") unless parts.empty?
      end
      m = /\A(\d+)(.+)/.match(rest)
      if m
        len = m[1].to_i
        body = m[2]
        return body[0, len] if body.length >= len
      end
      name
    end

    def self.parse_module(ir_text)
      forms = Sexp.parse_sexps(ir_text)
      source_name = ""
      layout = Types::DEFAULT_LAYOUT.dup
      globals_map = {}
      functions_map = {}
      fn_decls_map = {}

      forms.each do |form|
        next unless form.is_a?(Array) && !form.empty?

        case form[0].to_s
        when "ir-module"
          source_name = form[1].value if form.length >= 2 && form[1].is_a?(Str)
          form[2..].each do |sub|
            next unless sub.is_a?(Array) && !sub.empty? && sub[0].to_s == "layout"

            sub[1..].each do |item|
              layout[item[0].to_s] = item[1].to_s.to_i if item.is_a?(Array) && item.length == 2
            end
          end
        when "global"
          gv = parse_global(form, layout)
          globals_map[gv.name] = gv if gv
        when "function"
          fn = parse_function(form, layout)
          functions_map[fn.name] = fn if fn
        when "fn-decl"
          fd = parse_fn_decl(form)
          fn_decls_map[fd.name] = fd if fd
        end
      end

      ModuleInfo.new(source_name, layout, globals_map, functions_map, fn_decls_map)
    end

    def self.parse_global(form, layout)
      return nil if form.length < 5

      name = form[1].is_a?(Str) ? form[1].value : form[1].to_s
      raw_ty = form[2]
      is_const = raw_ty.is_a?(Array) && !raw_ty.empty? && raw_ty[0].to_s == "const"
      ty = Types.parse_type(raw_ty, layout)
      size = /\A\d+\z/.match?(form[3].to_s) ? form[3].to_s.to_i : 0
      align = /\A\d+\z/.match?(form[4].to_s) ? form[4].to_s.to_i : 1
      is_static = false
      is_extern = false
      annotations = []
      form[5..].each do |item|
        next unless item.is_a?(Array) && !item.empty?

        case item[0].to_s
        when "static" then is_static = true
        when "extern" then is_extern = true
        when "annotate"
          annotations << item[1].value if item.length >= 2 && item[1].is_a?(Str)
        end
      end
      GlobalVar.new(name, ty, size, align, is_static, is_extern, is_const, annotations)
    end

    def self.parse_fn_decl(form)
      return nil if form.length < 2

      name = form[1].is_a?(Str) ? form[1].value : form[1].to_s
      is_noexcept = false
      annotations = []
      form[2..].each do |item|
        next unless item.is_a?(Array) && !item.empty?

        case item[0].to_s
        when "noexcept" then is_noexcept = true
        when "annotate"
          annotations << item[1].value if item.length >= 2 && item[1].is_a?(Str)
        end
      end
      FnDecl.new(name, demangle(name), is_noexcept, annotations)
    end

    def self.parse_function(form, layout)
      return nil if form.length < 2

      name = form[1].is_a?(Str) ? form[1].value : form[1].to_s
      ret_type = Types.parse_type(Atom.new("void"), layout)
      params = []
      slots = {}
      body = []
      annotations = []
      is_noexcept = false
      is_static = false
      is_weak = false
      nonnull_indices = {}

      form[2..].each do |item|
        next unless item.is_a?(Array) && !item.empty?

        tag = item[0].to_s
        case tag
        when "ret"
          ret_type = Types.parse_type(item[1], layout) if item.length >= 2
        when "params"
          item[1..].each do |p|
            next unless p.is_a?(Array) && p.length >= 4 && p[0].to_s == "param"

            reg = p[1].to_s
            pname = p[2].is_a?(Str) ? p[2].value : p[2].to_s
            pty = Types.parse_type(p[3], layout)
            params << Param.new(reg, pname, pty, false)
          end
        when "noexcept" then is_noexcept = true
        when "static" then is_static = true
        when "weak", "weak attr" then is_weak = true
        when "annotate"
          annotations << item[1].value if item.length >= 2 && item[1].is_a?(Str)
        when "param-nonnull"
          nonnull_indices[item[1].to_s.to_i] = true if item.length >= 2
        when "slot"
          if item.length >= 5
            sname = item[1].is_a?(Str) ? item[1].value : item[1].to_s
            sty = Types.parse_type(item[2], layout)
            ssize = /\A\d+\z/.match?(item[3].to_s) ? item[3].to_s.to_i : 0
            salign = /\A\d+\z/.match?(item[4].to_s) ? item[4].to_s.to_i : 1
            slots[sname] = Slot.new(sname, sty, ssize, salign)
          end
        else
          body << item unless SKIP_FUNC_TAGS.include?(tag)
        end
      end

      nonnull_indices.each_key do |idx|
        params[idx].is_nonnull = true if idx >= 0 && idx < params.length
      end

      Func.new(name, demangle(name), ret_type, params, slots, body, annotations, is_noexcept, is_static, is_weak)
    end
  end
end
