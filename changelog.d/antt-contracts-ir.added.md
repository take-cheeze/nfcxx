- antt: the contracts of the magic comments (`scripts/antt-contracts.rb --ir=FILE`) travel in the IR: with `NFCXX_IR_CONTRACTS=FILE`
  the Path B lowering adds a `(contract "SYMBOL" (at "FILE" LINE) (name ...) (requires ...) (ensures ...))` form after the functions,
  bound to the function defined below the comment, and reports a contract with no function below it. Without the variable the IR
  is unchanged (`tests/pathb-ir/run.sh`); `tests/antt/run.sh` step 6, `docs/notes/antt-contracts.md`.
