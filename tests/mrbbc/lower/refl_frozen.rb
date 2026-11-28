class A
  def f
    self.frozen?
  end
end
r = [1.frozen?, nil.frozen?, :a.frozen?, true.frozen?, false.frozen?, A.new.frozen?, "abc".frozen?, [].frozen?,
 {}.frozen?, A.frozen?, A.new.class.frozen?, A.new.f]
r
