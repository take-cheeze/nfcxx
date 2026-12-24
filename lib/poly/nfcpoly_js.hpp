// Raw access to the JavaScript backend, for code that needs the nfcast-js API next to nfcpoly. Link nfcpoly_js.cpp and
// lib/ast/js/*.cpp; add -I lib/ast/js.
#pragma once
#include "nfcast_js.hpp"

#include "nfcpoly.hpp"

namespace nfcpoly {

// The nfcast-js State of the nfcpoly context (the interpreter is started if it is not yet). nfcpoly runs the promise jobs
// itself: leave jobs_on_return and job_error as they are.
nfcast::js::State& js_state(Context& ctx);
// The JavaScript value behind a Value of this backend (a script value, or a plain one converted). It is not rooted: pin it
// (nfcast::js::Ref) to keep it across code that runs JavaScript. Throws Error for a Value that is empty, whose context is
// gone, or that comes from another language.
nfcast::js::Value js_value(const Value& v);
// A Value for a JavaScript value of the context's State, shallow-decoded like any result of eval.
Value js_wrap(Context& ctx, nfcast::js::Value v);

}  // namespace nfcpoly
