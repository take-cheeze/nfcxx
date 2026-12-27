# nfld's link-time optimization with gcc (docs/notes/nfld.md): the objects of gcc -flto have their code as gcc's own tree, and a table of
# their names. The link is done twice. The first one reads the inputs with those tables, and so finds which definition of each name the
# program has and who asks for it; that is written for gcc's lto-wrapper, which compiles the trees together and says which object files
# it made. The second link has these in the place of the first object of link-time optimization, and nothing in that of the others.

module Nfld
  # A name in the table of an object of link-time optimization. kind: 0 defined, 1 weakly, 2 undefined, 3 undefined and weak, 4 common
  class TreeSymbol
    attr_reader :name, :group, :kind, :visibility, :size, :slot
    attr_accessor :symbol

    def initialize(name, group, kind, visibility, size, slot)
      @name = name
      @group = group
      @kind = kind
      @visibility = visibility
      @size = size
      @slot = slot
      @symbol = nil
    end

    def undefined? = @kind == 2 || @kind == 3
  end

  class ObjectFile
    attr_accessor :tables # (what section names say: [id, place, size] of each .gnu.lto_.symtab.ID; nil when nothing asks for them)

    # What lto-wrapper calls the file: a member of an archive is a place in it
    def tree_name
      return @name if @base == 0
      raise Unsupported, "#{@name}: link-time optimization in it, and its archive is not known" unless @name.include?("(")
      "#{@name[0, @name.rindex("(")]}@0x#{@base.to_s(16)}"
    end

    # The names of its tables: [id, TreeSymbol]
    def tree_symbols
      return @tree_symbols unless @tree_symbols.nil?
      @tree_symbols = []
      @tables.each do |id, pos, size|
        at = pos
        while at < pos + size
          name = cstring(at)
          at += name.bytesize + 1
          group = cstring(at)
          at += group.bytesize + 1
          kind, visibility, bytes, slot = @data.byteslice(at, 14).unpack("CCQ<V")
          raise Error, "#{@name}: its table for link-time optimization is damaged" if slot.nil? || kind > 4 || visibility > 3
          at += 14
          @tree_symbols << [id, TreeSymbol.new(name, group, kind, visibility, bytes, slot)]
        end
      end
      @tree_symbols
    end
  end

  class Linker
    attr_accessor :translated # (in the second link: [the names of the objects that the first one had, the files that gcc made,
                              # the COMDAT groups that are the trees'])

    ST_VISIBILITY = [0, 3, 1, 2].freeze # (of the table's 0 default, 1 protected, 2 internal, 3 hidden)

    # An object of link-time optimization in either link
    def add_trees(obj)
      unless @translated.nil?
        known, made, groups = @translated
        raise Unsupported, "#{obj.name}: the optimized code needs this member, which is of link-time optimization too" unless known.key?(obj.tree_name)
        unless @placed
          @placed = true
          made.each { |path| add_object(ObjectFile.new(path, File.binread(path), 0, File.size(path))) }
          groups.each { |name| @groups[name] = true } # (the trees' own ones: gcc has put out what is used of them)
        end
        obj.tree_symbols.each { |_, t| @asked << t.name if t.kind == 2 }
        return
      end
      @trees << obj
      obj.tree_symbols.each do |_, t|
        s = global(t.name)
        t.symbol = s
        other = ST_VISIBILITY[t.visibility]
        s.other = other if other != 0 && (s.other == 0 || other < s.other)
        taken = t.group.empty? ? nil : @groups[t.group]
        if t.undefined? || !(taken.nil? || taken.equal?(obj)) then reference(s, t.kind == 3)
        else
          @groups[t.group] = obj unless t.group.empty?
          define(s, obj, t.kind == 4 ? COMMON : t.kind == 1 ? WEAK : STRONG, nil, t.kind == 4 ? 16 : 0, t.size, 0)
        end
      end
    end

    # (what the trees ask for is in the program, though the optimized code may not: a member can have constructors)
    def read_asked
      return if @asked.empty?
      @asked.uniq.each do |name|
        s = global(name)
        @loads << [s.archive, s.member, s] if s.kind == LAZY
      end
      drain
    end

    # The first link knows every name: the trees are compiled, and the second link is made.
    def optimize
      check
      made = compile_trees
      again = Nfld.linker_for(@o)
      again.translated = [@trees.to_h { |obj| [obj.tree_name, true] }, made, @groups.keys.select { |name| @groups[name].is_a?(ObjectFile) }]
      @o.trace = false
      again.link
    ensure
      made.each { |path| File.delete(path) if File.file?(path) } unless made.nil? || ENV.fetch("COLLECT_GCC_OPTIONS", "").include?("'-save-temps")
    end

    def compile_trees
      raise Unsupported, "--wrap with link-time optimization" unless @o.wraps.empty?
      used = {} # the names that something else than the trees asks for
      @objects.each do |obj|
        i = obj.first_global
        while i < obj.nsyms
          used[obj.symbols[i].name] = true
          i += 1
        end
      end
      ([@o.entry] + @o.undefined).each { |name| used[name] = true }
      @o.defsyms.each do |name, text|
        used[name] = true
        text.scan(DEFSYM_NAME) { |n| used[n] = true }
      end
      own = @o.resolution.nil?
      list = own ? "#{@o.out}.res" : @o.resolution
      said = "#{list}.objects"
      asked = "#{list}.args"
      text = "#{@trees.size}\n".dup
      @trees.each do |obj|
        rows = obj.tree_symbols
        text << "#{obj.tree_name} #{rows.size}\n"
        rows.each { |id, t| text << "#{t.slot} #{id} #{resolution(obj, t, used)} #{t.name}\n" }
      end
      File.binwrite(list, text)
      words = ["-fresolution=#{list}", "-flinker-output=#{@shared ? "dyn" : @pic ? "pie" : "exec"}"] + @trees.map(&:tree_name)
      File.binwrite(asked, words.map { |w| w.gsub(/[\s\\'"]/) { |c| "\\#{c}" } }.join("\n") + "\n")
      raise Error, "#{@o.wrapper} failed" unless system(@o.wrapper, "@#{asked}", out: said)
      made = File.binread(said).split("\n").reject(&:empty?)
      raise Error, "#{@o.wrapper} made no object file" if made.empty?
      made
    ensure
      [said, asked, own ? list : nil].each { |path| File.delete(path) if !path.nil? && File.file?(path) }
    end

    # What gcc is told about a name of a tree
    def resolution(obj, t, used)
      s = t.symbol
      tree = !s.obj.nil? && !s.obj.tables.nil? && !s.obj.tables.empty?
      if t.undefined?
        return "UNDEF" if s.kind < SHARED
        return "RESOLVED_DYN" if s.kind == SHARED
        return tree ? "RESOLVED_IR" : "RESOLVED_EXEC"
      end
      return s.kind < WEAK || tree ? "PREEMPTED_IR" : "PREEMPTED_REG" unless s.kind >= WEAK && s.obj.equal?(obj)
      return "PREVAILING_DEF" if used.key?(t.name) || @wanted.key?(t.name)
      seen_outside?(s) ? "PREVAILING_DEF_IRONLY_EXP" : "PREVAILING_DEF_IRONLY"
    end

    # Whether the output's users can see the name
    def seen_outside?(s)
      return false if s.other == 1 || s.other == 2
      script = @o.version_script
      return false if !script.nil? && script.match?(s.name) && script.version(s.name) == :local
      lists = @o.dynamic_lists
      @shared || @o.export || (!lists.nil? && lists.match?(s.name))
    end
  end
end
