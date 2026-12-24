# Closed-world no-op stubs for the CRuby-only cache hooks in monomir-to-pathb.rb.
# Not loaded under CRuby; included only in the standalone mrbbc build.
module MonomirFunctionCache
  def self.open(_path, _key, _maps = nil)
    nil
  end

  class Store
    def lookup(_fn) = nil
    def store(_text) = nil
    def report = nil
    def counts = nil
    def add_counts(_counts) = nil
  end
end

class RustLeafCache
  def initialize(_dir); end
  def restore(_name, _header, _body) = false
  def finish = nil
end

# (the assembly cache, scripts/monomir-function-cache.rb: its hooks are CRuby's as well)
class MonomirAsmCache
  def self.open(_input, _context, _statics) = nil
  def declare(_name, _fn, _plain) = nil
  def fixed(_functions, _globals) = nil
  def lowered(_name) = nil
  def restore(_name) = false
  def restore_static(_name) = false
  def entry?(_key) = false
  def restored? = false
  def restores? = false
  def states = nil
  def merge_states(_states) = nil
  def finish = nil
end

# (the lowering in several processes, scripts/monomir-parallel.rb: CRuby's; never called here)
module MonomirParallel
  def self.lower(_functions, _bodies, _jobs, _lower_one, _lines, _asm_cache, _lowered) = false
  def self.each(_count, _work) = false
end
