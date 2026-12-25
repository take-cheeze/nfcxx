# Set.instance_methods(false) (concurrent-ruby wraps each public Set method of a subclass): CRuby's public names
m = Set.instance_methods(false)
[m.include?(:add), m.include?(:subset?), m.include?(:|), m.size > 50, m.include?(:freeze)]
