# method_defined?, instance_methods and respond_to? of the core classes answer from CRuby's lists (mrbbc_core_methods.inc).
class Integer; def triple; self * 3; end; end
class CmlBar; include Comparable; end
class CmlErr < StandardError; end
r = [Comparable.method_defined?(:between?), Integer.method_defined?(:+), Float.method_defined?(:floor),
     Symbol.method_defined?(:to_proc), Range.method_defined?(:each), Proc.method_defined?(:call),
     NilClass.method_defined?(:to_a), Kernel.method_defined?(:puts), Enumerable.method_defined?(:map),
     Object.method_defined?(:to_s), Integer.method_defined?(:nope), Integer.method_defined?(:upcase),
     Integer.method_defined?(:between?), Integer.method_defined?(:between?, false), Array.method_defined?(:each_slice, false),
     Symbol.public_method_defined?(:to_proc), Integer.private_method_defined?(:puts), TrueClass.method_defined?(:&),
     Exception.method_defined?(:message), CmlErr.method_defined?(:full_message), CmlBar.method_defined?(:clamp),
     Regexp.method_defined?(:match), MatchData.method_defined?(:pre_match), Struct.method_defined?(:each)]
r << [5.respond_to?(:times), :a.respond_to?(:to_proc), (1..2).respond_to?(:each), nil.respond_to?(:to_a),
      1.5.respond_to?(:floor), 5.respond_to?(:upcase), :a.respond_to?(:upcase), 5.respond_to?(:zork), 5.respond_to?(:triple)]
r << String.instance_methods.sort << String.instance_methods(false).size << Integer.instance_methods(false).sort.first(4)
r << Integer.instance_methods.include?(:triple) << Integer.instance_methods.include?(:between?)
r << Comparable.instance_methods.sort << Kernel.instance_methods.include?(:puts) << Array.public_instance_methods(false).size
r << NilClass.instance_methods(false).sort << Symbol.instance_methods(false).size << Range.instance_methods.size
r << Proc.instance_methods(false).sort
r
