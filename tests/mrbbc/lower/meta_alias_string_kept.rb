# alias_method and private_class_method of String names keep the names past the call: the runtime used to keep a pointer
# into a stack buffer of mrbbc_metadef as the method entry's name and the symbol table's, which later calls overwrite.
class KeptAlias
  def m(n)
    n * 2
  end
  alias_method "twice", "m"
  alias_method "double", :m
  def self.made = new
  def self.hidden_maker = new
  private_class_method "hidden_maker"
end
def churn(n) = n.zero? ? 0 : churn(n - 1) + [n, n.to_s, "x#{n}"].size
churn(300)
class KeptAlias
  alias_method "other_name_entirely", "m"
end
churn(300)
k = KeptAlias.made
hidden = begin
  KeptAlias.hidden_maker
  :called
rescue NoMethodError
  :private
end
public_names = [k.respond_to?(:twice), k.respond_to?("other_name_entirely")]
[k.twice(21), k.double(4), k.other_name_entirely(5), public_names, hidden]
