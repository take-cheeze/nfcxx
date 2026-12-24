- nfcast-js: more than one global object ("realm") in a `State`: `State::create_realm` and `State::enter_realm` for a host,
  and `ShadowRealm` for scripts. The test driver's `$262.createRealm` is one, so test262's cross-realm tests run now.
