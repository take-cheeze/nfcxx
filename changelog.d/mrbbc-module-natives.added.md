- mrbbc: `--module-natives=FILE` calls a native module function on its constant module through the host's C entry
  (`nfcx_modfn_<symbol>`), falling back to the send when an argument has another type.
