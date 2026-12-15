// The cycle collector over more kinds of object: an array that holds itself, an instance of a derived class that holds
// itself (the class has a base and a method), and a closure with a default parameter that calls itself. Each pass makes
// garbage of all three; the result is the sum of their values (checked under valgrind for the memory).
class Base {
  v = 3;
  function twice() { return v * 2; }
}
class Derived extends Base {
  link = null;
}
local total = 0;
local i = 0;
while (i < 10000) {
  local d = Derived();
  d.link = d;
  local a = [];
  a.append(a);
  a.append(i);
  local g = null;
  g = function(n, acc = 0) { if (n == 0) return acc; return g(n - 1, acc + 1); };
  total = total + d.twice() + a.len() + g(4);
  i = i + 1;
}
return total;
