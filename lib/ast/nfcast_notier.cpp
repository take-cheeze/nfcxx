// nfcast without its native tiers: link this file instead of nfcast_tier.cpp, nfcast_jit.cpp and nfcast_jitprof.cpp where a program
// cannot compile or load code at run time (a browser, a console) or does not want to. enable_tier does nothing then.
#include "nfcast_impl.hpp"
#include "nfcast_tier.hpp"

namespace nfcast {

bool tier_dispatch(State&, Closure*, Value*, int, Rets&) { return false; }
void tier_backedge(Frame&) {}
int tier_loop(Frame&, Node*, TierLoop*&, TierLoopState&, bool) { return 0; }
bool tier_replay(State&, Native*, Rets&) { return false; }
void tier_free(TierProto*) {}
void tier_init_from_env(State&) {}
void tier_shutdown(State&) {}
TierOptions::Route TierOptions::default_route() { return SharedObject; }
void State::enable_tier(const TierOptions&) {}
TierOptions State::tier_options() const {
  TierOptions o;
  o.mode = TierOptions::Off;
  return o;
}

}  // namespace nfcast
