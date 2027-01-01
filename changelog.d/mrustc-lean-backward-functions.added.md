- `scripts/mrustc-to-lean.rb` translates functions that return a reference: a `&mut` result is the value and a
  backward function that gives back the `&mut` parameters once the borrow ends, as in Aeneas
  ([docs/notes/mrustc-lean.md](docs/notes/mrustc-lean.md)).
