- `nfcxx nix daemon` (also `nfcxx nix-daemon`, or a link named `nix-daemon`): stock Nix can use the private store through its daemon protocol, on a Unix
  socket or, with `--stdio`, as the other side of `ssh-ng://`, so a machine with only nfcxx can be a store or builder for `ssh-ng://`. `trusted-users`,
  `--force-untrusted`. Remote builders now get content-addressed and impure derivations (with `ca-derivations` among their features), and
  realisations are copied to and from `ssh-ng://` stores (`docs/notes/nix.md`, "The daemon").
