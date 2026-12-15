// Churn of counted objects: every pass makes a table and a string that the next pass drops, so the counts are released
// as the loop goes (the result is the number of passes; the memory is checked under valgrind, not by this test).
local i = 0;
local last = null;
while (i < 100000) {
  local t = {};
  t.x <- "s" + i;
  last = t;
  i = i + 1;
}
return i;
