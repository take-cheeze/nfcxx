# frozen_string_literal: false

# send of a computed name that define_singleton_method made, redefined on the singleton class
module SK
  MU = Mutex.new
  def attrs(*as)
    as.each do |name|
      g = "__sync_#{name}"
      define_singleton_method(g) { nil }
      singleton_class.class_eval { private(g) }
      define_singleton_method(name) { MU.synchronize { send g } }
      define_singleton_method(:"#{name}=") do |val|
        singleton_class.class_eval do
          undef_method(g) if method_defined?(g) || private_method_defined?(g)
          define_method(g) { val }
        end
        val
      end
    end
  end
end
class J; extend SK; attrs :oh, :bh; end
p J.oh
J.oh = 5
p J.oh, J.bh
class J2 < J; end
p J2.oh
J2.oh = 7
p J.oh, J2.oh
