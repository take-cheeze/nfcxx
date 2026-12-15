- Path B borrow facts: a temporary whose address the lowering passes on through a pointer temporary (`return {j + 1, gt};`
  into a `std::pair` constructor) now lives to the end of its C++ full expression, instead of ending with the lowered
  statement that made it, a false `use-after-scope` under `-fborrowck`.
