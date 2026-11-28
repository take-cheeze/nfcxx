class A
  def f
    1
  end
end
A.new.respond_to?(:f, true)
