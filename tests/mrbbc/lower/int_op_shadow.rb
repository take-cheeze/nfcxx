# a top-level def of an operator is an Object method: Integer's own stays in force
def %(o) = :object_mod
def &(o) = :object_and
def >>(o) = :object_shr
a = 17
b = 5
[a % b, a & b, a | b, a ^ b, a >> 1, -a % b, self % 1, self & 1, self >> 2]
