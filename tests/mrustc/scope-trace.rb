# Preloaded into scripts/monomir-to-pathb.rb by check-scope.rb: notes every name that the lowering of a function looks up in
# the module's tables, and fails where one is not in what the function's cache key covers (MonomirScope).
module ScopeTrace
  NAME = /ZR[\w$]+/
  @reads = 0
  @bad = {}

  class << self
    attr_accessor :scope, :types

    def begin(name, fn)
      @name = name
      @allowed = scope.names(fn[:header], fn[:body]).to_h { |n| [n, true] }
      @text = fn[:header] + "\n" + fn[:body]
      # The lowering's own tables by type would hide the reads of all but the first function.
      $tsa_cache_types = $rtp_cache_types = nil
    end

    def stop = @name = nil

    def read(table, key)
      return unless @name

      @reads += 1
      key = key.first if key.is_a?(Array)
      text = key.to_s.gsub("__DOLLAR__", "$")
      names = text.scan(NAME)
      ok = table == :paths && names.empty? ? @text.include?(text) : names.all? { |n| @allowed[n] }
      ok &&= table == :paths || !names.empty? || !ScopeTrace.known?(table, key)
      @bad[[@name, table, text]] = true unless ok
    end

    # A name in no mangled form that the module has all the same: it has to be in the version (MonomirScope#rest).
    def known?(table, key)
      hash = scope.instance_variable_get(:"@#{table}")
      !hash.nil? && Hash.instance_method(:key?).bind_call(hash, key) && !scope.traced_rest.include?(key)
    end

    def watch(hash, table)
      %i[[] key? fetch dig include? has_key?].each do |m|
        hash.define_singleton_method(m) do |*args, &block|
          ScopeTrace.read(table, args.first)
          super(*args, &block)
        end
      end
      # (a walk over a whole table depends on all of it)
      %i[each each_key each_value each_pair find any? select map values keys key count].each do |m|
        hash.define_singleton_method(m) do |*args, &block|
          ScopeTrace.walk(table, m)
          super(*args, &block)
        end
      end
    end

    def walk(table, method)
      @bad[[@name, table, "#{method} over the table"]] = true if @name
    end

    def finish
      @name = nil
      puts "reads #{@reads}"
      @bad.each_key { |fn, table, key| puts "OUTSIDE #{fn}: #{table} #{key}" }
      exit 1 unless @bad.empty?
    end
  end
end

# (the types are a local of the script: this is the pass that is given them last)
class << MonomirDrops
  alias plain_plans plans
  def plans(functions, types)
    ScopeTrace.types = types
    plain_plans(functions, types)
  end
end

class MonomirScope
  alias plain_initialize initialize
  def initialize(**tables)
    # (its own copies, so that what it reads is not traced)
    plain_initialize(**tables.transform_values(&:dup))
    ScopeTrace.scope = self
    ScopeTrace.watch(ScopeTrace.types, :types)
    ScopeTrace.watch($statics_types, :static_types)
    ScopeTrace.watch($extern_map, :externs)
    ScopeTrace.watch($abi_table, :types)
    ScopeTrace.watch(tables[:paths], :paths)
    ScopeTrace.watch(tables[:iterators], :iterators)
    ScopeTrace.watch(tables[:drop_plans], :drop_plans)
    ScopeTrace.watch(tables[:forwarders], :forwarders)
    $statics_names.define_singleton_method(:include?) do |name|
      ScopeTrace.read(:statics, name)
      super(name)
    end
  end

  def traced_rest
    @traced_rest ||= [@types, @static_types, @iterators, @drop_plans, @externs].flat_map(&:keys)
  end
end

class MonomirAsmCache
  def declare(name, fn, _sound)
    (@traced ||= {})[name.gsub("__DOLLAR__", "$")] = fn
  end

  # (asked when a function's lowering starts)
  def left?(name)
    fn = @traced[name.gsub("__DOLLAR__", "$")]
    ScopeTrace.begin(name, fn) if fn
    false
  end

  def restore_static(*) = false
  def static_refs = []
  def refs(_name) = []
  def fixed(*) = nil
  def lowered(*) = nil
  def finish = ScopeTrace.finish
end

# Every function is lowered, also what nothing refers to.
class MonomirNeeded
  def take
    ScopeTrace.stop
    all = @all ? {} : @functions.transform_values { true }
    @all = true
    all
  end
end

class MonomirFunctionCache
  def lookup(_fn) = nil
  # (the function is done: what follows is the next one's own header, or the module's end)
  def store(_text) = ScopeTrace.stop
end
