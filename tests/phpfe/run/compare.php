<?php
// PHP 8 loose and strict comparison, the spaceship operator, numeric strings.
function show($v) { var_dump($v); }
show(1 == "1"); show("abc" == 0); show("1" == "01"); show("10" == "1e1"); show(100 == "1e2");
show(null == false); show([] == false); show("0" == false); show("" == null); show("a" == "a ");
show(1 === 1.0); show("1" === "1"); show([1, 2] === [1, 2]); show([1, 2] == [2 => 1]); show(["a" => 1, "b" => 2] == ["b" => 2, "a" => 1]);
show(["a" => 1, "b" => 2] === ["b" => 2, "a" => 1]);
show("abc" < "abd"); show("Z" < "a"); show(null < -1); show(2 < "10"); show("2" < "10"); show("abc" < "b");
show(1 <=> 2); show(2 <=> 2); show("b" <=> "a"); show([1, 2, 3] <=> [1, 2, 4]); show(1.5 <=> 1.5);
show(INF > PHP_INT_MAX); show(NAN == NAN); show(true > false); show(" 1" == 1); show("1 " == 1);
show(1 != 2); show(1 <> 1); show("1" !== 1); show(3 >= 3); show(3 > 3.5);
