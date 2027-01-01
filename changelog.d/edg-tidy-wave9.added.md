edg-tidy: Wave 9 Tier 1 checks — `bugprone-exception-escape` (a `throw` in a
`noexcept` function outside a `try` block) and
`cppcoreguidelines-avoid-const-bool-pointers` (`bool *`, including
`const bool *` / `bool const *`). Tests in `tests/edg-tidy/run.sh` (section 23).
