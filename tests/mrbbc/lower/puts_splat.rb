# Kernel#puts, Kernel#print, Kernel#warn with splat arguments (*args)
def log(*args)
  puts(*args) if false
  print(*args) if false
  warn(*args) if false
  args.size
end

[log("a", "b"), log]
