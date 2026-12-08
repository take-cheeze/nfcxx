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

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_email.rb` tests the unchanged `Email.is_valid?`, `downcase`, `obfuscate`,
`obfuscate_part` and `cleanup_alias` methods extracted from the pinned `email.rb` snapshot. The reference loads
the original complete file; the unused `mail` require is satisfied by an empty fixture because no parsing methods
are called. `EmailAddressValidator.valid_value?` is a controlled validity flag on both sides. This tests the real
String type guard, obfuscation and alias-cleanup behavior, not email-address validity or MIME parsing.

The 70 cases run in all layouts and GC modes (420 comparisons): masking lengths, multiple domain components,
preserved top-level domains, rejected addresses, non-String inputs and alias punctuation/Unicode. Obfuscation
inputs are ASCII; the runtime's byte-based String indexing is not equivalent to CRuby character indexing for
internationalized addresses. Alias cleanup includes UTF-8 text because it does not index or count characters.

The 40 `downcase` cases cover mixed/already-lowercase addresses, empty strings, punctuation/whitespace, frozen
inputs, controlled validation rejection and nil/Integer/boolean inputs. They compare result type and text, verify
that conversion leaves the original input unchanged, and record whether the validator was called so the non-String
guard is observable. Japanese text with ASCII domain letters checks preservation of uncased UTF-8 bytes. Case
conversion is ASCII-only in the native runtime; Unicode case mappings are outside this coverage. Address validity
continues to be a fixture flag, including deliberately accepted malformed strings.

The supporting primitive tests check rightmost String partition, in-place Array mapping and String/Class type
checks, plus mutation, frozen receivers, invalid types/arities and unsupported construction/enumeration. `map!`
follows the pinned mruby's initial-length loop: appended elements are not visited and a frozen empty array is
returned unchanged. The mutation fixture's `.want` was recorded with the pinned mruby interpreter; these cases
are deliberately not compared with MRI's different mutation semantics. `String.new` remains explicitly refused
at runtime, as does subclassing core String; exposing the constant must not create incorrectly tagged objects.

## Email part selection

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_parts.rb` tests the unchanged pinned `Email.extract_parts` body.
Its 54 cases run in three layouts with default/stress GC (324 comparisons). They cover multipart text/HTML parts,
missing parts, nil decoded values, single-part content types, exact case-sensitive `text/html` substring matching,
charset suffixes, UTF-8 text and embedded NUL bytes. Typed, length-prefixed output distinguishes nil, false,
Integers and empty strings. A call trace also compares multipart/type checks, part selection and decoding order.

The reference loads the original complete email file; an empty `mail` require and explicit Mail/decoded-part
fixtures supply the dependency boundary. `Mail.new(raw)` selects a controlled fixture rather than parsing MIME.
This establishes selection and safe-navigation behavior, not MIME parsing, charset decoding, transfer-encoding
handling or mail delivery.

Native String-pattern `String#[]` now returns a fresh, unfrozen copy of the matched pattern or nil, including
empty matches, frozen receivers/patterns, embedded NUL and valid UTF-8 text. Its focused fixture also checks dynamic
`__send__` dispatch and copy identity in every layout/GC mode. Integer indexing remains byte-based; Regexp/Range
indices, coercion and encoding-tag semantics remain outside this increment.

## Authentication-Results parsing and verdicts

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_auth.rb` covers the unchanged `initialize`, `results`, `verdict`,
`action`, private `calc_verdict` and `parse_header` methods from the pinned `email/authentication_results.rb`. The Ruby reference loads the complete
original file. Cases include RFC 8601-style examples, comments, versions, quoted server IDs/reasons/properties,
several methods/properties, empty/multiple headers and exact trusted-server filtering. The entry mutates its input
after first use and repeats `results` to verify caching. A length-prefixed serializer compares every parsed field
and distinguishes nil from an empty string without relying on interpreter-specific Hash inspection formatting.

The 76 cases run in three layouts with default/stress GC (456 comparisons). Verdict cases check the trusted-server
requirement, case-insensitive DMARC method/result names, ignored SPF/DKIM/unknown outcomes, pass/fail severity across
multiple results/headers, and action selection (`fail` enqueues, other verdicts accept). Appending a conflicting
parsed result after the first verdict also checks verdict/action memoization. The unchanged severity pipeline uses
native `Array#flat_map`, `filter_map`, argument-form `index`, and blockless `max`.

The accompanying primitive fixtures check one-level flattening, preserved nil/false/zero values, truthy mapped
results, empty/frozen inputs, receiver growth, symbol blocks, custom methods, equality, nonlocal returns and break,
plus unsupported arities/blocks and coercions. `flat_map` currently rejects program-defined `to_ary` coercion.
`max` compares Integers, numeric pairs, String pairs or Symbol pairs; custom/other comparisons raise
NotImplementedError, and comparator blocks or a count argument are refused. Explicit `.want` files record these
unsupported runtime paths rather than treating them as mruby-compatible results.

The native fixture receives headers as an Array; a narrow Kernel `Array` identity adapter does not test general
coercions. SiteSetting is an explicit configured service-ID fixture. Native service IDs use an ASCII blank/equality
facade rather than reopening String with ActiveSupport methods. Regex constants are expanded by CRuby from the
actual upstream definitions, retaining source and option bits, then supplied as native Regexp bindings. Thus
native Regexp interpolation/constant construction is not covered. Immutable aliases bridge lexical constant
lookup, as in the URL fixtures. Parsing bodies, result filtering and cache logic remain unchanged.

This exercises parsing, service-ID selection and DMARC verdict/action calculation. Live mail ingestion, delivery
and Discourse boot remain outside the fixture.

## Referrer assembly and UTF-8 truncation

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_referrer.rb` compares the unchanged pinned `normalize_referrer`,
`filter_query` and `normalized_path` bodies against CRuby. Its 39 cases run in three value layouts and both GC modes
(234 comparisons), covering absent parsed URIs/hosts, trailing slashes, tracking-query removal, retained encoding,
and ASCII/UTF-8 boundaries at the 2,000-byte limit. Each possible cut inside a two-, three- or four-byte UTF-8
character is exercised in both the path and query; the truncated incomplete suffix must be removed.

The reference and native programs receive the same explicit parsed-URI and normalized-host fixtures. `parse_uri`
and `normalize_host` are replaced at that boundary; Addressable parsing, punycode, host normalization and their
rescue paths are outside this test. The host facade supplies blankness and string conversion; the query facade
and membership-only Set adapter are the same narrow dependencies used by the existing URL helper suite. The
immutable `MAX_LENGTH`/tracking aliases retain the existing lexical-constant limitation.

`bundle exec ruby tests/bc2cpp/mrbbc_scrub.rb` tests native `String#scrub` independently against CRuby because the
pinned mruby build has no scrub method. It treats native byte strings as UTF-8 and supports a default/nil U+FFFD
replacement or a valid UTF-8 String replacement, including empty strings. Valid receivers bypass replacement
validation; invalid receivers reject non-String/invalid replacements. The corpus includes all non-NUL single
bytes, deterministic malformed byte sequences, overlong forms, surrogates, out-of-range codepoints and truncated
prefixes. Literal cases cover NUL, input preservation, fresh unfrozen copies, dynamic dispatch and user overrides.
Block, bang and extra-argument forms are refused; program-defined `to_str` coercion raises NotImplementedError.
Encoding tags, transcoding and non-UTF-8 encodings remain unsupported.

## Production mode (overlay applied)

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_production.rb` compiles the anonymous cache key builder as a production
discovery build has it: the pinned `lib/middleware/anonymous_cache.rb` fixture with `worlds/discourse/overlay/0002` applied
by `patch`. The method `__compiled_key_builder` is extracted from the patched file with Prism and compiled unchanged,
then compared with CRuby's `build_cache_key`, which generates the same builder from `eval` in the pristine fixture.
The 8 cases use the 12 `key_*` values (`production/key_helper.rb`), including nil, booleans, Unicode and the
key/segment punctuation `=`, `|`, and `,`. They run in three layouts with default/stress GC (48 comparisons).

The patched file's class-variable guard now compiles with the rest of the file: class variables, lexical constants,
`Hash#map` with a block, and `Hash#to_a` are all lowered (`mrbbc_classvars.rb`, `mrbbc_lexical_consts.rb`,
`mrbbc_hash_map.rb`, `mrbbc_range_slices.rb` for the run-time `to_a` contract). The production test compares the whole
overlay-patched file's `build_cache_key` with CRuby's.
The overlay's `0001` change (`MethodProfiler.ensure_discourse_instrumentation!` returns `false`) is compiled by
`bundle exec ruby tests/bc2cpp/mrbbc_discourse_profiler.rb`: the pinned `upstream/method_profiler.rb` with the patch
applied, the whole file, no method extracted or adapted. `production/profiler_entry.rb` runs a production request's
calls (the guard twice, `start`/`stop`/`transfer`/`clear` with and without a carried profile, the callback registry,
`Thread.current` by Symbol and String key, the monotonic clock, `GC.stat`, and the SQL logger's `Rails` NameError) and its
output is compared with CRuby on the same patched file (3 layouts, default/stress GC). Timings are printed as their
classes, never values. The String `class_eval` of `patch` is checked natively to stop the program with
NotImplementedError. Rails boot, PostgreSQL, Redis and the bundle are outside these checks; see
`scripts/discourse-discover.sh` for the production boot discovery.

## Site path and site title

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_site.rb` covers two more pinned methods that have no Rails dependency:

- `BrowserPageviewEventUrlNormalizer.normalize_site_path`: scheme and host checks, the path fallbacks, byte-limit truncation
  with UTF-8 scrubbing, and the 2-, 3- and 4-byte boundaries. The CRuby reference loads the complete snapshot, with
  `parse_uri` as an explicit fixture (a `scheme|host|path|query` token). Its ActiveSupport `present?`, `blank?` and
  `presence` are replaced in the native body by the named helpers `fixture_present?`, `fixture_blank?` and
  `fixture_presence`. Each replacement must match exactly once.
- `Email.site_title`: the `SiteSetting.email_site_title.presence || SiteSetting.title` fallback, with a `SiteSetting`
  fixture. The reference loads the complete `email.rb` with an empty `mail` stub on the load path.

The references pin `LANG=C.UTF-8`. Under another locale, CRuby reads ARGV as US-ASCII, and `scrub` then replaces every
byte of a multi-byte input; the native runtime always treats input as UTF-8.

It runs 25 `normalize_site_path` cases and 9 `Email.site_title` cases, 204 comparisons over three layouts with
default/stress GC.

Not covered: the `SiteSetting` service itself. `normalize_host` and `parse_uri` are covered by
`mrbbc_discourse_host.rb` (below), which uses a deterministic Addressable fixture rather than Addressable itself.

## Host parsing with Addressable's boundary

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_host.rb` compiles the pinned `normalize_host` and `parse_uri`, which
`rescue Addressable::URI::InvalidURIError`. The fixture (`host_fixture.rb`) parses deterministically: a space or the word
`invalid` raises; otherwise it splits scheme, host, path and query. The CRuby reference loads the full snapshot.
Native adaptation: ActiveSupport `blank?` becomes `fixture_blank?` (each replacement must match once). 19 cases, 114
comparisons over three layouts with default/stress GC. The `rescue` runs through the protected region of
`mrbbc_rescue.rb`.


## Whole files: ColorMath, Base62 and Gaps

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_numeric.rb` compiles the pinned `lib/color_math.rb`, `lib/base62.rb` and
`lib/gaps.rb` whole and unchanged: no method is extracted, adapted or replaced, and none has a dependency to stand in for.
The CRuby reference requires the same snapshots. `numeric_entry.rb` calls every method:

- `ColorMath.brightness`, `relative_luminance`, `contrast_ratio`, `scale_color_lightness` and `dark_light_diff`, and
  `ColorMath::Converters.hex_to_rgb`, `rgb_to_hex`, `rgb_to_hsl`, `hsl_to_rgb` and `hue_to_rgb`: 3- and 6-digit colors in both
  cases, non-hex digits, a leading `-` that `to_i(16)` reads, out-of-range channels, the RuntimeError of a wrong length,
  Integer and Float HSL inputs, and each branch of `hue_to_rgb`.
- `Base62.encode` and `decode` and the `KEYS_HASH` the module body builds (`KEYS.each_char.with_index.to_h`): zero,
  negatives (nil), the 62 boundaries, Integers past 64 bits (Bignum `%`, `/`, `**`, `*` and `+`), and round trips.
- `Gaps` (`initialize`, `find_gaps`, `before`, `after`, `empty?`): interior and trailing gaps, nil and empty inputs (the
  `nil` key of an empty subset), a subset element missing from the original, and identical lists.

A typed, length-prefixed serializer writes nil, booleans, Integers, Floats (`to_s`), Strings, Arrays and Hashes. The 129
cases run in three layouts with default/stress GC (774 comparisons).

## Whole file: TextCleaner

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_text.rb` compiles the pinned `lib/text_cleaner.rb` whole and unchanged:
`title_options`, `clean_title`, `clean`, `normalize_whitespaces`, `downcase`, `upcase` and `capitalize`, with the class
variable that holds `Regexp.new` of the Unicode spaces and `Regexp::IGNORECASE`. `SiteSetting` is the explicit
configuration fixture of `text_entry.rb` (`title_prettify`, `allow_uppercase_posts`, `title_remove_extraneous_space` and
`default_locale` from the arguments). Cases cover each option of `clean` on its own and together, every setting combination
of `title_options` (whose Hash is compared too), deduplicated `!`/`?`, all-caps titles, first-letter capitalization, trailing
periods, space before end punctuation, interior/Unicode/zero-width spaces, invalid UTF-8 (scrubbed), CJK and emoji text, and
the `tr_TR` locale, whose `case_option: :turkic` runs `downcase(:turkic)`, `upcase(:turkic)` and `capitalize(:turkic)`
(I to U+0131, i to U+0130, and back). `clean_title` must leave its argument unchanged. 112 cases in three layouts with
default/stress GC (672 comparisons).

The boundary: the runtime's case mappings without an option are ASCII-only, as the pinned mruby's are, and with an option it
maps ASCII letters, U+0130, U+0131 and caseless characters only. So the inputs change case only in those characters; a
Turkish title that needs another non-ASCII mapping (`ÇOK GÜZEL`) is checked to stop with NotImplementedError in each layout
(3 more checks), rather than being mapped differently from CRuby. Unicode case mapping in general remains outside.

## Whole files: BrowserDetection and ContentBuffer

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_utils.rb` compiles the pinned `lib/browser_detection.rb` and
`lib/content_buffer.rb` whole and unchanged: no method is extracted, adapted or replaced, and neither has external
dependencies. The CRuby reference requires the same snapshots. `utils_entry.rb` exercises:

- `BrowserDetection.browser`, `.device` and `.os`: nil, empty string, unknown user agents, and all supported browser,
  device and OS patterns (19 cases).
- `ContentBuffer#initialize`, `apply_transform!` (`:delete` single-line and multi-line, `:insert` single-line and
  multi-line) and `to_s` (4 cases).

The 23 cases run in three layouts with default/stress GC (138 differential checks).
