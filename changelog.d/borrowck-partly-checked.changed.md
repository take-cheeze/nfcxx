- `-fborrowck` no longer calls a function "partly checked" for a call that can reach none of its locals, and gives the real reason when a
  function has such a call and something else that it can't follow. A getter that returns a pointer to a type the file only passes on has a summary.
