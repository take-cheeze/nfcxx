# STR_CMP_IC: the literal of a != is the site's one String for a String only; another class's != gets a new one each time.
class Keep
  attr_reader :got
  def ==(o)
    @got = o
    o << "+"
    false
  end
end
def ne(a) = a != "lit"
k = Keep.new
p ne(k), k.got, ne("lit"), ne(k), k.got, k.got.frozen?, ne("li"), ne("lit"), ne(:lit), ne(nil), ne([])
