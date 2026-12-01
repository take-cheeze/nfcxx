# The program side of the native gem test: Counter is defined natively (driver.cpp), before this runs.
c = Counter.new(5, 2)
c.add(3)
puts c.value
puts Counter.new(1).value
