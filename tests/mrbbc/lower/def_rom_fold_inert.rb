# A `public :name` after defs and constants the lowering knows run no code (literal freezes, a constant's arithmetic, a
# symbol literal) takes effect in the def table, as it does at the call.
class FoldInert
  LIMIT = 4 * 3 + 1
  NAMES = %w[a b].freeze
  KEYS = { x: 1 }.freeze
  TAG = :"fold tag"
  private
  def hidden; 1; end
  def shown; LIMIT; end
  public :shown
  def tail; NAMES.size + KEYS.size; end
  public :tail
end
f = FoldInert.new
h = begin; f.hidden; rescue NoMethodError; :private_hidden; end
[f.shown, f.tail, h, FoldInert::TAG, FoldInert::NAMES.frozen?]
