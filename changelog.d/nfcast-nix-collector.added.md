- nfcast-nix has a garbage collector for hosts that evaluate for long (`State::collectAfter`, `docs/notes/nfcast-nix.md`, "The collector"). nfcpoly's
  `"nix"` uses it, so the C++ objects that a script dropped are released while the context is open (`nix_collect(ctx)`: at once), and so does
  `nfcxx nix repl`.
