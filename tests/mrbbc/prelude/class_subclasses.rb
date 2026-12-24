# Class#subclasses, and respond_to? of a class
class A; def self.x = 1; end
class B < A; end
p A.subclasses
p A.respond_to?(:new), A.respond_to?(:x), A.respond_to?(:attr_reader), A.respond_to?(:instance_method), A.respond_to?(:puts), Comparable.respond_to?(:new)
# a singleton class has none (CRuby leaves the singleton classes of the subclasses out)
class SubsParent; end
class SubsChild < SubsParent; end
def subs_of(k) = k.subclasses
p subs_of(SubsParent), subs_of(SubsParent.singleton_class), subs_of(SubsParent.singleton_class.singleton_class)
