- nfcast-js: the evaluator does the operators of two numbers in its loop, remembers where an object kept a named property
  (and the global object a global), and fuses the commonest instruction pairs. On `tests/nfcast-js/bench` (new: three
  programs timed against Node.js and other engines) an integer kernel takes a third of the time it took (8.4 s to 2.8 s),
  object-heavy code three quarters; quickjs-ng is still 1.4 to 1.6 times faster. `docs/notes/nfcast-js.md`, "Speed".
