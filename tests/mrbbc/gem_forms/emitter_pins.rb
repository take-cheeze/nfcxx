# Pins that are not a local of the same scope: an instance variable, a class variable, an expression and a local of an enclosing
# method from inside a block (net-imap's `in ESearchResult(tag: ^tag)`). The .want is CRuby's.
class P
  @@cv = 3
  def initialize = @iv = 2
  def outer(tag)
    [tag, "x", 2, 3, 7].map do |v|
      case v
      in ^tag then "tag"
      in ^@iv then "iv"
      in ^@@cv then "cv"
      in ^(3 + 4) then "expr"
      else "no"
      end
    end
  end
end
result = P.new.outer("t1")
result
