# Reopening Module and Class: the methods a program defines there (instance methods of Module, and of Class) are found for every module and class value, after the singleton methods and before Object's, and in the class body's self calls.
class Module
  def tag_name = "mod:#{name}"
  def self.root = :modroot
  def my_attr(n) = define_method(n) { 42 }
end
class Class
  def kind = :a_class
end
module Plain; end
class Foo; my_attr :answer; end
r = [Foo.tag_name, Plain.tag_name, Foo.kind, Foo.new.answer, Module.root, Foo.respond_to?(:tag_name), Plain.respond_to?(:kind)]
r
