# Kernel answers for its own builtins: its functions (exit, puts) are private, the rest public; another module has none.
module KmvM
end
names = [:exit, :puts, :raise, :to_s, :inspect, :nope]
names.map do |n|
  [Kernel.private_method_defined?(n), Kernel.public_method_defined?(n), Kernel.method_defined?(n),
   Kernel.private_method_defined?(n, false), KmvM.private_method_defined?(n), KmvM.method_defined?(n),
   Object.private_method_defined?(n)].map { |v| v ? "t" : "-" }.join
end
