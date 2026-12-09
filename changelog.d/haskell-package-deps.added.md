- Haskell inputs: `scripts/setup-microhs.sh PKG` takes `NAME`, `NAME-VERSION` or `NAME=git+URL[#BRANCH]` and installs the
  dependencies mcabal reports missing, from the git repositories MicroHs's own package list names or else from Hackage
  (Stackage, which mcabal's resolver needs, is not reachable). See `docs/notes/haskell.md`, section 5.
