class KeywordIterator
  def visit(a, scale: 2, **options)
    yield(a * scale, options)
  end
end

def forward(target, name, args, options, &block)
  target.__send__(name, *args, **options, &block)
end

def fixed(target, name, &block)
  target.__send__(name, 4, scale: 3, &block)
end

target = KeywordIterator.new
first = forward(target, :visit, [3], { scale: 5, tag: :ok }) { |value, options| [value, options] }
second = forward(target, 'visit', [7], {}) { |value, options| break [value, options] }
third = fixed(target, :visit) { |value, options| [value, options] }
[first, second, third]
