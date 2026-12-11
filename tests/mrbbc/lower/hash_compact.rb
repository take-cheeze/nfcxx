# Hash#compact: a new Hash without the pairs whose value is nil, in order; the receiver is unchanged (JsonApiKit's
# Fieldsets.parse compacts the parsed fieldsets)
h = { a: 1, b: nil, 'c' => false, d: nil, e: [nil] }
c = h.compact
[c, h.size, c.equal?(h), {}.compact, { x: nil }.compact.empty?, c.keys]
