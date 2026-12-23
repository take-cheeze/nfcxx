# method_defined? is true for a public or protected instance method only (CRuby's rule): a private one, one made private
# later, an undefined one and a module's private one are not, with a literal name or one built at run time.
module MdvM
  def m_pub; end
  private
  def m_priv; end
end
class MdvA
  include MdvM
  attr_reader :ar
  attr_accessor :acc
  def pub; end
  def later; end
  def gone; end
  undef_method :gone
  def self.cm; end
  def self.cp; end
  private_class_method :cp
  define_method(:dm) { 1 }
  private
  def priv; end
  attr_writer :aw
  protected
  def prot; end
  private :later
end
class MdvB < MdvA
  def own; end
  private def bpriv; end
  public :priv
  undef_method :dm
end
class MdvC < MdvA
  private :pub
end
names = [:priv, :prot, :pub, :later, :gone, :ar, :acc, :acc=, :aw=, :dm, :m_pub, :m_priv, :cm, :cp, :nope, :own, :bpriv,
         :to_s, :puts]
rows = names.map do |n|
  [MdvA.method_defined?(n), MdvA.method_defined?(n, false), MdvA.method_defined?(n, true), MdvB.method_defined?(n),
   MdvB.method_defined?(n, false), MdvC.method_defined?(n), MdvM.method_defined?(n), MdvA.public_method_defined?(n),
   MdvA.private_method_defined?(n), MdvA.protected_method_defined?(n)].map { |v| v ? "t" : "-" }.join
end
pre = "pr"
sc = MdvA.singleton_class
[rows, MdvA.method_defined?(pre + "iv"), MdvA.method_defined?((pre + "ot").to_sym), MdvA.method_defined?("pu" + "b"), MdvB.method_defined?(pre + "iv"), MdvA.method_defined?(pre + "iv", false), MdvA.method_defined?("later"), [:cm, :cp, :pub].map { |n| [sc.method_defined?(n), sc.private_method_defined?(n)] }]
