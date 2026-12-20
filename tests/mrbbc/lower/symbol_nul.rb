# a symbol with a NUL byte is a symbol of its own
h = { :"\0a" => 1, :a => 2 }
[h[:"\0a"], h[:a], :"\0a" == :"\0b"]
