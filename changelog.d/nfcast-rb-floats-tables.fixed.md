- nfcast-rb: runs mrbbc's current lowering again (`MRBBC_BACKEND=nfcast-rb tests/mrbbc/lower/run.sh`): the `double`
  operators and `double` arguments of the Float fast paths, the checked `cdiv` and `crem`, globals initialized with
  addresses (the names tables of table-driven defs and literal runs), and labels inside an `if`.
