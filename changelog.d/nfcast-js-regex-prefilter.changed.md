- nfcast-js: a regular expression whose every match contains some text (`\w+Exception\b`, `[a-z_]+\.fixed\.md`) looks for that
  text first, which takes under 1 ms on 4 MB where it took 62 to 84 ms; one of alternatives (`foo|bar|baz`) is tried
  only where the first three characters fit one of them (30 to 10 ms).
