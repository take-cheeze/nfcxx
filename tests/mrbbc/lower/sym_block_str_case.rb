# A Symbol block naming a String case mapping or strip, yielded by a program method (the block forwarded with &) and called
# by a builtin iterator
def apply(value) = yield(value)
def forward(value, &) = apply(value, &)

def all
  out = [apply('Mixed Case', &:upcase), apply('Mixed Case', &:downcase), forward('mixed case', &:capitalize)]
  out << forward('MiXeD', &:swapcase) << apply('  pad  ', &:strip) << apply('  pad  ', &:lstrip) << apply('  pad  ', &:rstrip)
  out << %w[a b].map(&:upcase)
  out
end

all
