# respond_to? of core values, by names the program wrote (one through a method's parameter), and a super into a builtin:
# with --literal-respond-to the cut method lists answer, and no reflection (mrbbc_core_extra) is linked
class Oops < StandardError
  def initialize(what)
    super("oops #{what}")
  end
end

def field?(obj, name)
  obj.respond_to?(name)
end
p [[1].respond_to?(:each), {a: 1}.respond_to?(:upcase), "a".respond_to?(:upcase), nil.respond_to?(:upcase),
   5.respond_to?(:times), 5.respond_to?(:upcase), field?("a", :center), field?([], :center), Oops.new(1).message]
