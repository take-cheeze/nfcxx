# Module#< and <= of a singleton class value against a module its owner extends (concurrent-ruby's
# `self.singleton_class < SafeInitialization`)
module Safe; end
module Other; end
class Base
  extend Safe
end
class Sub < Base; end
class Plain; end
[Base.singleton_class < Safe, Sub.singleton_class < Safe, Plain.singleton_class < Safe, Base.singleton_class <= Safe,
 Base.singleton_class < Other, Base.singleton_class > Safe]
