# method_defined? and its visibility forms of String, Array and Hash (and of their subclasses) answer for the classes'
# builtin methods; a class's singleton class has new and allocate as public methods and the hooks as private ones.
class MdcK; def x; end; private; def y; end; end
class MdcS < String; def extra; end; end
class MdcA < Array; end
sc = MdcK.singleton_class
r = [String.method_defined?(:upcase), String.method_defined?(:nope), String.method_defined?("upcase"), String.method_defined?(:upcase, false),
 Array.method_defined?(:each), Array.method_defined?(:upcase), Hash.method_defined?(:merge), Hash.method_defined?(:push),
 MdcS.method_defined?(:upcase), MdcS.method_defined?(:upcase, false), MdcS.method_defined?(:extra, false), MdcA.method_defined?(:push),
 String.public_method_defined?(:upcase), String.private_method_defined?(:upcase), String.protected_method_defined?(:upcase),
 String.method_defined?(:to_s), String.method_defined?(:puts), String.private_method_defined?(:puts),
 MdcK.method_defined?(:upcase), MdcK.method_defined?(:x), MdcK.method_defined?(:y),
 sc.public_method_defined?(:new), sc.private_method_defined?(:new), sc.method_defined?(:new), sc.public_method_defined?(:allocate),
 sc.private_method_defined?(:inherited), sc.public_method_defined?(:inherited), sc.public_method_defined?(:nope)]
r
