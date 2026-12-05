# Fiber#transfer: to a new fiber (its arguments are the block's), back to the root (the value of the transfer the root
# waits in), to a fiber that transferred (the value of its transfer), and to the running fiber (its arguments). A block
# that ends after a transfer entered it returns to the root, whose waiting transfer (or resume) gets its value.
root = Fiber.current
r = []
f = Fiber.new do |a, b|
  r << [:f_start, a, b]
  x = root.transfer(a + b)
  r << [:f_got, x]
  y = root.transfer
  r << [:f_got, y]
  :f_done
end
r << f.transfer(1, 2)
r << f.transfer(:x)
r << f.transfer(3, 4)
r << f.alive?
r << root.transfer
r << root.transfer(5)
r << root.transfer(6, 7)
me = Fiber.new do
  cur = Fiber.current
  [cur.transfer, cur.transfer(8), cur.transfer(9, 10)]
end
r << me.transfer
r << Fiber.new { |*a| a }.transfer([1, 2])
r << Fiber.new { |a, b| [a, b] }.transfer([1, 2])

# ping-pong between two fibers, then back to the root
log = []
p1 = p2 = nil
p1 = Fiber.new do
  3.times { |i| log << [:a, i, p2.transfer(i * 10)] }
  root.transfer(:pingpong_done)
end
p2 = Fiber.new do |x|
  loop do
    log << [:b, x]
    x = p1.transfer(x + 1)
  end
end
r << p1.transfer
r << log
r << [p1.alive?, p2.alive?]

# a resumed fiber transfers to another, whose block ends: the root's resume gets its value
q2 = Fiber.new { :q2_end }
q1 = Fiber.new { q2.transfer; :q1_never }
r << q1.resume
r << [q1.alive?, q2.alive?]
r << q1.transfer
r << q1.alive?

# a suspended fiber (it yielded) can be transferred to: the yield gets the arguments
s = Fiber.new { a = Fiber.yield(1); [:s, a] }
r << s.resume
r << s.transfer(:t)

# transfers in a chain, each fiber passing on what it got
c3 = Fiber.new { |v| root.transfer(v + [3]) }
c2 = Fiber.new { |v| c3.transfer(v + [2]) }
c1 = Fiber.new { |v| c2.transfer(v + [1]) }
r << c1.transfer([0])
r
