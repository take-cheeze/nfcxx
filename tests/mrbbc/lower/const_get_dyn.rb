class A
  class B
    V = 9
  end
  W = 4
end
n = "A::B"
[Object.const_get(n) == A::B, Object.const_get("A::B::V"), A.const_get(:W), Object.const_get(:A) == A]
