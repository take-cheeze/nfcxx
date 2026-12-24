- nfcpoly's JavaScript runs on nfcast-js (`lib/ast/js`), compiled with the host, instead of QuickJS-NG:
  `scripts/setup-poly-js.sh` and the JavaScript part of `scripts/setup-poly-host.sh` are gone, and nothing is downloaded. The
  raw access changed with the engine: `js_state`, `js_value` and `js_wrap` of `nfcpoly_js.hpp` take the place of
  `js_context` and the `JSValue` functions. Script-owned C++ objects are released by a collection, not as soon as nothing
  refers to them; error messages are worded as V8's. nfcast-js gained `State::define`, `State::plain_object`,
  `State::job_error`, `Result::parse_error` and a prototype for `State::host_object`.
  nfcast-js itself now builds with nfcxx, on both back ends.
