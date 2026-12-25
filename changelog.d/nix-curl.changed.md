- `nfcxx nix` downloads with its own libcurl, AWS-LC and nghttp2 (`scripts/setup-curl.rb`), not with the program `curl`: connections are kept
  for the whole command and archives that break off are resumed, for about two thirds of the time and half of the CPU of a large copy. New settings
  `http-connections`, `http2` and `ssl-cert-file`, and `NIX_CONF_DIR`. `~/.curlrc` is not read any more. Building it needs CMake and no longer
  the development files of OpenSSL (`docs/notes/nix.md`, "Downloads").
