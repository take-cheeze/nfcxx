- A Path B program with one object built by the gcc backend (the default backend's fallback for a file Path B refuses,
  built with `-c`): a `throw` in the Path B objects crashed (or terminated). The gcc object's throw pulled `libC.a`'s
  type_info members into the link, whose weak RTTI vtables replaced libstdc++'s for the whole program. The Path B link
  now takes EDG's runtime from a copy of `libC.a` with those symbols local, after libstdc++ (`scripts/pathb-ldrt.rb`).
  An exception still does not pass between the gcc object and the Path B objects. `tests/cxx-driver/run.sh`.
