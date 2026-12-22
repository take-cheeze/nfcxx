- nfcast count build: the AST interpreter counts the 16 bytes of storing a global (`X = 1`, `function f() end`) and those of each
  field, element and global of an assignment with several targets, as the bytecode interpreter did.
