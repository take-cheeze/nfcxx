# Discourse URL method coverage

Run `bundle exec ruby tests/bc2cpp/mrbbc_discourse.rb` after building mrbbc and QBE and installing the hosted-runtime
prerequisites documented in `docs/notes/mrbbc-pathb.md`.

`upstream/` contains unmodified source snapshots from Discourse at the commit in `worlds/discourse/PIN`.
`manifest.json` records that commit and each file's SHA-256; the test rejects a stale pin or modified snapshot.
The upstream GPL license is included. Set `DISCOURSE_CHECKOUT` to a checkout/export of that commit to additionally
compare the snapshots with its `lib/` files; CI uses the vendored snapshots and needs no network or Rails installation.

The Ruby reference loads the complete original files. The native test extracts these methods with Prism:

- `GitUrl.normalize`: SSH remotes and GitHub `.git` suffix normalization.
- `BrowserPageviewEventUrlNormalizer.filter_query`: tracking-key removal, retained order/duplicates, percent encoding,
  empty fields, values containing `=`, case-sensitive keys, and all 12 tracking parameters.
- `BrowserPageviewEventUrlNormalizer.normalized_path`: nil/empty paths and trailing slash removal.

The 36 cases run in three value layouts, with default GC and a collection before every allocation (216 comparisons).
The supporting `Array#reject` tests cover truthiness, empty/frozen receivers, original elements, receiver growth,
symbol blocks, break/return, program overrides, invalid block types and refused arities/blockless enumeration.

## Adapter boundaries

This is method-level coverage, not a Discourse boot or a full URL-normalizer world. There is no URI parsing, Rails,
database, Redis, plugin loading or real Set implementation in the test.

The reference supplies `blank?` for nil/text and represents the immutable tracking-name Set as an Array. The native
adapter supplies equivalent narrow `FixtureQuery`, `FixtureSet` and `FixtureUri` interfaces. The tracking constant's
constructor is adapted to that membership-only Set facade; the copied filtering/path method bodies are unchanged.
GitUrl's singleton-class wrapper becomes an explicit singleton method, preserving its method body. Because general
lexical constant lookup is not implemented in mrbbc, immutable fixture constants are also mirrored at Object; this
does not test lexical shadowing or constant reassignment. These dependencies are explicit so passing these tests
cannot be mistaken for compiling the complete upstream files or booting Discourse.

## Email text helpers

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_email.rb` tests the unchanged `Email.is_valid?`, `obfuscate`,
`obfuscate_part` and `cleanup_alias` methods extracted from the pinned `email.rb` snapshot. The reference loads
the original complete file; the unused `mail` require is satisfied by an empty fixture because no parsing methods
are called. `EmailAddressValidator.valid_value?` is a controlled validity flag on both sides. This tests the real
String type guard, obfuscation and alias-cleanup behavior, not email-address validity or MIME parsing.

The 30 cases run in all layouts and GC modes (180 comparisons): masking lengths, multiple domain components,
preserved top-level domains, rejected addresses, non-String inputs and alias punctuation/Unicode. Obfuscation
inputs are ASCII; the runtime's byte-based String indexing is not equivalent to CRuby character indexing for
internationalized addresses. Alias cleanup includes UTF-8 text because it does not index or count characters.

The supporting primitive tests check rightmost String partition, in-place Array mapping and String/Class type
checks, plus mutation, frozen receivers, invalid types/arities and unsupported construction/enumeration. `map!`
follows the pinned mruby's initial-length loop: appended elements are not visited and a frozen empty array is
returned unchanged. The mutation fixture's `.want` was recorded with the pinned mruby interpreter; these cases
are deliberately not compared with MRI's different mutation semantics. `String.new` remains explicitly refused
at runtime, as does subclassing core String; exposing the constant must not create incorrectly tagged objects.
