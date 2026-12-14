- mrbbc: a `mrbbc_lower` self call whose target is the one method of its name in a class the static facts prove is an
  instance of that class binds directly, as the C++ backend's direct call proof did; an explicit receiver the facts
  prove an instance binds its `initialize` (`mrbbc_lower`); a hot-path self call inside a block whose method home is
  an instance method binds too. The warm-up sends of the hot loops bind where they could not before.
- mrbbc: an `eval` of a String that lowers to `mrbbc_eval_string` no longer marks the whole program rebindable: the
  raising branch cannot redefine a method, so the closed-world proof stays available for every site around it, and the
  one `attr_reader id` inside `Optcarrot::Config` no longer blocks every identifier's direct call.
- Onigmo 6.2.0 builds again on GCC 14+ (`-Wno-error=incompatible-pointer-types` in `tests/mrbbc/runtime/onigmo.sh`),
  unblocking the mrbbc native optcarrot and the lowerer suite on this host's GCC 15.2.
