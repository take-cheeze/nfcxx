class C
  [:a].each { |n| attr_reader n }
end
C.new.a(1)
