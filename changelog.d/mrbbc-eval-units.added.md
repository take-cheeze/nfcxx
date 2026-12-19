- mrbbc prototype: `class_eval` and `module_eval` of a String (also with a file and line) run a compiled unit when the build
  recorded the source (`scripts/mrbbc-eval-units.rb discover` and `generate`; `tests/bc2cpp/mrbbc_eval_units.rb`). The methods
  the strings define lower as the program's own. A source with no unit is still NotImplementedError.
