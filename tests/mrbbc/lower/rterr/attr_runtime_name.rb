class C
  ["1x"].each { |n| attr_reader n }
end
C.new
