h = {"a" => 1, "b" => 2}
[h.fetch("a"), h.fetch("z", 99), h.fetch("z", nil), {1 => 2}.fetch(1), [10, 20, 30].fetch(1), [10, 20, 30].fetch(-1), [10, 20, 30].fetch(9, "d"), [10, 20, 30].fetch(1.0)]
