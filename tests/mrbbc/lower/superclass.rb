class A
end
class B < A
end
B.superclass == A ? 5 : 6
