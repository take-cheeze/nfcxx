- Path B: an OpenMP task that only reads a shared scalar declared without an initializer (the variable of the loop that makes the tasks)
  gets its value again, as with gcc; the facts about such variables' lifetimes were taken for a use of the address.
