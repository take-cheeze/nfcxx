# The IL of a program that keeps N values, most of them in slots of the frame, which change places in a loop, and that calls a function with
# N arguments: with -n no register is free for an exchange, and with a large N the offsets are out of the reach of most instructions.
#   ruby tests/pathb-cg/swap.rb N [w] > FILE.il   (w: the class of an address)
n = ARGV[0].to_i
ptr = ARGV[1] || "l"
puts "export function w $main() {\n@s"
n.times { |i| puts "  %a#{i} =l call $id(l #{i})" }
puts "@l"
n.times { |i| puts "  %x#{i} =l phi @s %a#{i}, @l %x#{i ^ 1}" }
puts "  %i =l phi @s 0, @l %j\n  %j =l add %i, 1\n  %c =w cultl %j, 6\n  jnz %c, @l, @e\n@e\n  %s0 =l copy 0"
n.times { |i| puts "  %t#{i} =l mul %s#{i}, 3\n  %s#{i + 1} =l add %t#{i}, %x#{i}" }
want = (0...n).reduce(0) { |s, i| (s * 3 + (i ^ 1)) % 2**64 }
puts "  %w =w cnel %s#{n}, #{want}"
puts "  %l =l call $last(#{(0...n).map { |i| "l #{i + 7}" }.join(", ")})\n  %v =w cnel %l, #{n + 6}\n  %r =w or %w, %v\n  ret %r\n}"
puts "export function l $id(l %x) {\n@s\n  ret %x\n}"
puts "export function l $last(#{(0...n).map { |i| "l %p#{i}" }.join(", ")}) {\n@s\n  %a =#{ptr} alloc8 16\n  storel %p#{n - 1}, %a\n  %x =l call $id(l %p0)\n  %r =l loadl %a\n  %y =l add %x, %r\n  %z =l sub %y, 7\n  ret %z\n}"
