# A stub for the CRuby-only leaf cache's hook in monomir-to-pathb.rb (scripts/pathb-object-cache.rb).
# Not loaded under CRuby; included only in the standalone mrbbc build.
class RustLeafCache
  def self.open(_dir) = nil
  def restore(_name, _header, _body) = false
  def finish = nil
end
