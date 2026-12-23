- Path B: functions that are the same but for the types their pointers point to (`std::vector<A*>::push_back` and
  `std::vector<B*>::push_back`) become one before the inliner (`--merge-functions` of `scripts/pathb-ir-flat.rb`). Two functions
  still have two addresses. Not with `-g`, `--profile`, `-fsanitize=address` or `-fsafe-pointers`; `NFCXX_MERGE_FUNCTIONS=0` turns it off.
