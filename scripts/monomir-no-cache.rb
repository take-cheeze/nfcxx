# Closed-world no-op stubs for the CRuby-only cache hooks in monomir-to-pathb.rb.
# Not loaded under CRuby; included only in the standalone mrbbc build.
module MonomirFunctionCache
  def self.open(_path, _key)
    nil
  end

  class Store
    def lookup(_fn) = nil
    def store(_text) = nil
    def report = nil
  end
end

class RustLeafCache
  def initialize(_dir); end
  def restore(_name, _header, _body) = false
  def finish = nil
end
