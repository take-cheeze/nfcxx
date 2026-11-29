def use(x:)
  x
end
h = { x: [1] }.freeze
[use(**h), h, h.frozen?]
