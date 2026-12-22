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
at runtime; exposing the constant must not create incorrectly tagged objects (a program's subclass of String is an instance of the
class whose bytes are a String's: `string_subclass*.rb`).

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

## Whole file: ONPDiff

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_onpdiff.rb` compiles the pinned `lib/onpdiff.rb` whole and unchanged; it has
no external dependencies. `onpdiff_entry.rb` runs `diff`, `short_diff` and `paragraph_diff` on `|`-separated token lists
(empty sides, identical lists, insertions, deletions and replacements), and the comparison budget: a factor of 0 raises
`ONPDiff::DiffLimitExceeded`, whose readers and message (an Exception subclass that calls `super(msg)`) are compared. 12
cases in three layouts with default/stress GC (72 comparisons).

## Whole files: MobileDetection, HttpUserAgentEncoder and MarkdownLinker

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_more.rb` compiles the pinned `lib/mobile_detection.rb`,
`lib/http_user_agent_encoder.rb` and `lib/markdown_linker.rb` whole and unchanged. `more_entry.rb` covers
`mobile_device?` and `modern_mobile_device?` on iPhone, iPad, Android, desktop and over-long user agents;
`HttpUserAgentEncoder.ensure_utf8` on nil, UTF-8, BINARY with invalid bytes and US-ASCII input (the encoding name and bytes
are compared); and `MarkdownLinker#create` and `#references` across two reference blocks. 11 cases in three layouts with
default/stress GC (66 comparisons).

## Whole files: Version, TimelineLookup, Plugin::Filter, SecondFactor::AuthManagerResult and Onebox::FileTypeFinder

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_lookup.rb` compiles six pinned files whole and unchanged: `lib/version.rb`,
`lib/timeline_lookup.rb`, `lib/plugin/filter_manager.rb`, `lib/plugin/filter.rb`, `lib/second_factor/auth_manager_result.rb`
and `lib/onebox/file_type_finder.rb`. Snapshots under `lib/` subdirectories keep their path in `upstream/` and in the manifest.
The one fixture is `lookup_prelude.rb`, which declares `module SecondFactor` (Discourse defines it in files the test does not
load); `auth_manager_result.rb` opens the class as `class SecondFactor::AuthManagerResult`. `lookup_entry.rb` covers:

- `Discourse::VERSION`: the module body's `defined?(::Discourse::VERSION)` guard, `STRING.split`, the parts, `&.split(...)&.[](1)`
  and `private_constant :PARTS` (an explicit `VERSION::PARTS` read is NameError).
- `TimelineLookup.build`: the default and explicit `max_values`, sampling every n-th tuple, the always-kept last tuple, repeated
  days, early return on a non-Array tuple, and generated inputs of 50 to 1,000 tuples.
- `Plugin::Filter` and `FilterManager`: the memoized manager, filters applied in order, an unknown name, and `register`'s
  ArgumentError for a block of the wrong arity or no block (a bare `raise ArgumentError`, whose message is the class name).
- `SecondFactor::AuthManagerResult`: each status's predicates and `data`, and the ArgumentError for an unknown status. Its
  message ends with `STATUSES.inspect`, whose Hash format differs between CRuby 3.3 and 3.4; the text before it and the status
  names it lists are compared, not the Hash format. `STATUSES` is a private constant.
- `Onebox::FileTypeFinder.from_file_name`: the extensionless names and the multi-part extensions (case-insensitive), the last-dot
  split, a trailing dot, dot files, and names with no extension.

17 cases in three layouts with default/stress GC (102 comparisons).

These files needed two runtime fixes. A class opened as `class A::B` at the top level now reads its constants with CRuby's
cref: `A::B`, then the top level, not `A` (the lowering writes the scope `A|B`; `lower/scoped_class_consts.rb`). An exception
raised or made without a message (`raise Klass`, `raise Klass, nil`, `Klass.new`) has the class's name as its message and
`to_s` (`lower/exception_default_message.rb`). A program-defined `to_s` is not used as the message: CRuby's `message` calls
it, mruby's does not.

## Whole file: TinyJapaneseSegmenter

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_segmenter.rb` compiles the pinned `lib/tiny_japanese_segmenter.rb` (1,491
lines) whole and unchanged: the `CHARTYPE` table of `Regexp.compile`d UTF-8 character classes (kanji numerals, kanji,
hiragana, full- and half-width katakana, Latin and digits), the score tables (constants of String-keyed Hashes), and
`TinyJapaneseSegmenter.segment`, which walks `text.chars` and adds the table scores of each window of characters, types and
previous labels. `segmenter_entry.rb` segments each argument and prints the word count and the words, so an empty word shows.
The 31 texts in 9 runs cover nil, empty and whitespace-only input, single characters, numerals, half- and full-width forms,
repeated kana, mixed Latin text, emoji and other 4-byte characters, accented Latin, punctuation, tabs and newlines, and a long
paragraph. 54 comparisons over three layouts with default/stress GC.

## Whole files with Rails dependencies: ImageSizer, Slug, Enum, NotificationLevels and TrustLevel

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_rails.rb` compiles the pinned `lib/image_sizer.rb`, `lib/slug.rb`,
`lib/enum.rb`, `lib/notification_levels.rb` and `lib/trust_level.rb` whole and unchanged. They call Rails, which mrbbc does not
compile. What they call is supplied by three files that both the CRuby
reference and the native build load:

- `active_support_prelude.rb`: a stand-in for the ActiveSupport 8.1 core extensions they use, written to ActiveSupport's
  definitions: `blank?`, `present?` and `presence` on nil, booleans, Integer, Float, Symbol, Array, Hash and String;
  `String#truncate`; `String#parameterize` with `transliterate` (I18n's default approximations table, copied under the MIT
  license, and `?` for any other non-ASCII character); and `Array#extract_options!`.
- `rails_fixtures.rb`: `SiteSetting` (the slug method, default locale, image limits and default trust levels, set by the entry),
  `I18n.with_locale` (records the locale and yields), `I18n.t` (its `default:` option, else the key marked as `t(key)`), and
  `Emoji::EMOJI_CODE_REGEXP` as the pinned `app/models/emoji.rb` defines it.
- `cgi_fixture.rb`: `CGI.escape`.

`--activesupport` also runs the reference with the real `activesupport` and `cgi` gems in place of the stand-in and the CGI
fixture, and requires the same output for every case. This checks the stand-in itself. It needs the gems installed
(activesupport 8.1.4.1, the pinned `Gemfile.lock`'s) and is not run in CI.

`rails_entry.rb` covers:

- `ImageSizer.resize` and `crop`: sizes within both limits, over either or both, the `max_width`/`max_height` options over the
  settings, String and Float sizes, String settings, and blank sizes (nil, empty and whitespace Strings) that return nil.
- `Slug.for` by the `slug_generation_method` setting and by the `method:` keyword: `ascii` (accented Latin transliterated,
  apostrophes dropped, other scripts removed), `encoded` (whitespace to `-`, reserved characters removed, downcased,
  percent-encoded, no truncation), and `none`; a nil setting (ascii); emoji codes removed; numbers-only slugs and blank results
  falling back to the default; underscores and repeated or edge dashes; and truncation to the default 255 and to a given length.
  `Slug.for(nil)` raises in the `ascii` and `encoded` generators in CRuby too, so nil is passed with `none` only.
- The stand-in's own methods on their own.
- `Enum`, a subclass of Hash: built from member names (with and without `start:`), from a Hash, and empty; `[]` by name and by
  number, missing members and repeated values, `valid?`, `only` and `except` (which keep the class), `merge` and `merge!`,
  `dup`, `==` with a Hash both ways, and Hash's own methods on an `Enum`. `NotificationLevels.all` and `topic_levels` (an alias
  value, memoized). `TrustLevel.levels`, `TrustLevel[]` with valid levels and with ones that raise `InvalidTrustLevel`, `valid?`
  and `compare`, `name` through `I18n.t`, and `calculate` for users with a manual, group or invite level and with the
  `default_trust_level` and `default_invitee_trust_level` settings changed.

53 cases in three layouts with default/stress GC (318 comparisons, and 53 more with `--activesupport`).

Not covered: Unicode normalization (the inputs are NFC already), ActiveSupport's `tidy_bytes` (the inputs are valid UTF-8), I18n
locale rules, and `truncate` of non-ASCII text. The native `String#length` counts bytes, as the pinned mruby's does, and CRuby
counts characters, so the entry calls `truncate` on ASCII text only. Slug truncates only the ASCII its generators make.
`String#ascii_only?` was added to the runtime for `transliterate` (`lower/str_ascii_only.rb`).

For `Enum`, an instance of a program's subclass of Hash is a Hash value that carries its class. Hash's builtins apply to it.
The subclass's own methods take precedence, including `[]` and `[]=`. `dup`, `clone` and `merge` keep the class, as in CRuby
and mruby. Self calls in the subclass's methods (`update`, `fetch`, `key`, `has_key?`) are lowered as calls on self. `super`
in its `initialize` is Hash's (no argument, or a default value). Also added for it: `Hash[...]`, `Hash#update`, `Array#zip`
of a Range, Hash or Set, and `[]` of a program class's own `self.[]` (`TrustLevel[level]`) (`lower/hash_subclass.rb`,
`lower/ary_zip_enum.rb`). Not covered: a block to the subclass's `new` (a default proc), its `ancestors`, and the Hash
methods where CRuby and mruby disagree on the result's class (`to_h`, `except`, `invert`, `compact`). These return a plain Hash
natively, as CRuby's `to_h`, `except` and `invert` do.

## Whole files with Rails dependencies: the site-setting validators

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_validators.rb` compiles 30 of the pinned `lib/validators/*.rb` whole and
unchanged: the validators a site setting names in `config/site_settings.yml`. Each has `valid_value?(value)` and
`error_message`, and they read `SiteSetting`, call `I18n.t` and use ActiveSupport's `blank?`/`present?`. These come from
`active_support_prelude.rb` and `validators_fixtures.rb`, which both the CRuby reference and the native build load:

- `SiteSetting`: the settings the validators read, assigned by the entry before each run. A setting the entry did not assign
  raises KeyError, so a validator that reads an unexpected setting fails the test. `email_polling_enabled?` (Discourse's
  own method) and `enforce_second_factor?` (an enum setting, whose `?` form gives its value) are settings here too.
- `I18n.t`: the key and its interpolation options, marked (there are no translations).
- `CategoriesController::MIN_CATEGORIES_TOPICS`, as the pinned controller defines it (5).
- `Category.exists?(id)`: true for the fixture's categories 1 and 2.
- `UserNameSuggester.sanitize_username`: a simplified stand-in (downcase, drop characters outside `[a-z0-9_.-]`, strip
  leading and trailing punctuation). The pinned suggester reads site settings and Unicode tables.

`validators_entry.rb` runs eight groups. For every value, each line prints `valid_value?` and then `error_message`, because
several validators keep state from one call for the next (`@valid`, `@error_message_key`, `@regexp`).

- lists: `ColorListValidator` (`\h{6}` per `|`-separated item; empty items, a trailing `|`, `\z` against a newline) and
  `MarkdownLinkifyTldsValidator`.
- regex: `RegexpListValidator` on lists that compile and lists that do not. The rescue of `RegexpError` keeps the failing
  pattern. The message is Onigmo's in CRuby and mruby-onig's natively, so it is left out of the comparison. The group also
  runs the `RegexSettingValidation` mixin in a host class, with and without `regex:` and `regex_error:`.
- numbers: `CategorySearchPriorityWeightsValidator` (low, high and another name, whose key `String#[](regexp, 1)` finds
  nil), `CategoriesTopicsValidator`, `DeleteRejectedEmailAfterDaysValidator`, `ContentLocalizationLocalesValidator` and
  `DefaultComposerCategoryValidator`.
- logins: `EnableLocalLoginsViaCodeValidator` through each of its error keys, `EnableLocalLoginsViaEmailValidator`,
  `EnableSsoValidator` (an empty or blank URL, a short secret, enforced second factor) and `SsoOverridesEmailValidator`.
- email: `EnablePrivateEmailMessagesValidator`, `ReplyByEmailEnabledValidator` and `GoogleOauth2HdGroupsValidator` (blank,
  nil and whitespace-only settings).
- locale: `AllowUserLocaleEnabledValidator`, `ContentLocalizationCrawlerParamValidator` and
  `LanguageSwitcherSettingValidator`.
- misc: `SearchTokenizeChineseValidator`, `SearchTokenizeJapaneseValidator`, `ExternalSystemAvatarsValidator`,
  `SelectableAvatarsModeValidator` and `UnicodeUsernameValidator`.
- more: `AllowedIframesValidator` and `CspScriptSrcValidator` (each `|`-separated item against an anchored regexp, in an
  `it` block), `CssColorValidator` (hex forms and the named colors, case-insensitive, and nil),
  `VideoConversionEnabledValidator` through each of its error keys, `RandomUsernameWordListValidator` and
  `AllowUncategorizedTopicsValidator`.

8 groups in three layouts with default/stress GC (48 comparisons). The runtime gained `String#[](regexp)` and
`String#[](regexp, n)` (`lower/str_regex_aref.rb`; a negative `n` counts as CRuby counts it) and the `RegexpError` class,
which `rescue RegexpError` needs (`lower/regexp_error_rescue.rb`).

The CRuby reference is the Ruby that runs the driver, and it must be 3.4 or newer, because two validators' blocks use `it`.
The driver stops with a message under an older Ruby. mrbbc compiles `it` as `_1`.

Not covered: the validators that query models beyond `Category.exists?`, parse with `Mail` (`EmailAddressValidator`) or
JSON schemas (`ObjectsSettingValidator`), connect to a server (`POP3PollingEnabledSettingValidator`), or read files and other
services.

## Whole files with Rails dependencies: TopMenu, ThemeMetadata, Acl::Permissions, DomainChecker, EmojiConverter and TruncateLogsFormatter

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_services.rb` compiles the pinned `lib/top_menu.rb`, `theme_metadata.rb`,
`acl/permissions.rb`, `onebox/domain_checker.rb`, `markdown_endpoint/emoji_converter.rb` and `truncate_logs_formatter.rb`
whole and unchanged. What they call outside themselves comes from `services_fixtures.rb`: `SiteSetting.blocked_onebox_domains`,
`UpcomingChanges.enabled?` (true, false, or the ArgumentError of a change not registered yet), `Discourse.filters` and
`anonymous_filters` as the pinned `lib/discourse.rb` defines them, `Emoji` (the pinned code regexp, and a small table for
`custom?`, `resolve_alias` and `lookup_unicode`), and ActiveSupport's `Logger::SimpleFormatter` and
`TaggedLogging::Formatter` (only the names: the formatter defines its own `call`). `services_entry.rb` runs five groups:

- menu: `TopMenu.choices`, `crawler_homepage_choices` and `homepage_choices` for each `UpcomingChanges` answer, the rescue
  of its ArgumentError included, and `ThemeMetadata::OFFICIAL_THEMES` (a Set's `to_a`).
- acl: `Acl::Permissions.new`. It checks each name against `/\A[a-z][a-z0-9_]*\z/` and `respond_to?(name, true)`, defines a
  singleton reader with `define_singleton_method`, and freezes. Valid, repeated and invalid names, and a name the object
  answers already (`values`).
- domains: `Onebox::DomainChecker.is_blocked?` against nil, empty and `|`-separated settings in mixed case, with exact,
  subdomain, look-alike, empty, nil and Symbol hosts.
- emoji: `MarkdownEndpoint::EmojiConverter.convert`. Its `gsub` block reads `Regexp.last_match(1)` and covers custom emoji,
  aliases, skin tones, unknown and denied codes, nil and an Integer.
- logs: `TruncateLogsFormatter#call` with one argument and with four, under and over the limit, with trailing newlines
  kept, and a zero limit.

5 groups in three layouts with default/stress GC (30 comparisons). The runtime and lowering gained:

- `Regexp.last_match` and `last_match(n)` (`lower/regexp_last_match.rb`). The last match is one global here, not CRuby's
  per-frame `$~`, so a block that runs other matches before reading it would see theirs. The fixtures run none.
- `respond_to?` of a builtin method name on an instance of a plain program class (`lower/respond_to_plain_object.rb`). That
  means no builtin class, Struct, Data or `extend` in its chain. Before, any name some mruby builtin class has (IO's
  `read`, Method's `owner`) was refused. Now such an object answers false for every name outside
  `mrbbc_object_names.inc`. That table is the union of CRuby's and the pinned mruby's Object, Kernel and BasicObject
  methods, generated by `scripts/mrbbc-object-names.rb`. A name inside it (`freeze`, `inspect`) is still refused, so the acl
  group does not pass those names.
- `respond_to?` of an object's own singleton methods (`define_singleton_method`, `def obj.x`).

Not covered: `post_action_result.rb` (it includes `has_errors.rb`, which needs ActiveModel), and non-ASCII log messages
(`String#length` counts bytes natively).

## Whole files with Rails dependencies: JsonApiKit names and version changes

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_json_api_kit.rb` compiles 26 files of the pinned `lib/json_api_kit` whole and
unchanged, in load order:

- the `Name` kinds: `Name` and `Name::ResourceScope`, and `Field`, `Filter`, `Sort`, `Anchor`, `Relationship`, `Member` and
  `Type`, each a `Data.define` with a block that includes one of them;
- the `VersionChange` pieces: the changes (`PassThrough`, `Rename`, `Merge`, `Split`, `TypeRename`), `NameChanges` with its
  `Transformations` and `TypeRenames`, `Converter` and `Converter::Tuple`, and the declarations (`Declaration`,
  `RenamedName`, `RenamedAttribute`, `MergedAttributes`, `SplitAttribute`);
- `ExistingValues` and `ExistingValues::Previous`.

The files use Ruby 3.4's `it` throughout, so the CRuby reference must be 3.4 or newer (the driver stops under an older
Ruby). The ActiveSupport methods they call come from `json_api_kit_fixtures.rb`: `Array#many?` and `#sole`, `Object#try`
(with a block, or a name the object answers), `deep_dup`, and `String#pluralize(count)` for the words the messages pluralize.
`try(:arity)` calls `arity` by name, because mrbbc lowers `public_send` only for the program's methods.

`json_api_kit_entry.rb` runs five groups:

- names: `convert` and `convert_type` of each kind (a resource-scoped name converts its type too), `to_s`, `==` and
  `eql?` of Data values, `to_h`, and the frozen `DERIVED_FROM_AN_ATTRIBUTE`.
- declare: each declaration's transformations, and the `Fault` of each check (both converters or neither, at least two
  names, one source name, distinct names, a callable that does not answer `call`, a converter of the wrong arity), and the
  base class's `NotImplementedError`.
- changes: `Transformations` up and down for renamed and merged attributes, `affects?`, `current_names` and
  `previous_names` (an unknown name passes through via the hash's default proc), the `Conflict` of a name changed twice or two
  names changed into one, `TypeRenames`, and a split's pairs.
- convert: a converter's `Failure` and its `convert_names`, a tuple converter's `InvalidResult` for too few and too many
  values, and the arity checks of a lambda, a splat lambda and a non-callable.
- existing: `ExistingValues.for` and `Previous#fetch` over a stub change (the values a merge needs to go down, a
  `deep_dup` of an Array, and the `ConversionFailure` of a converter that raises), and `Merge#current_pairs` that completes
  its sources from the existing values.

5 groups in three layouts with default/stress GC (30 comparisons). The runtime and lowering gained:

- `Exception#message` as a self call in a program's exception class (`lower/exception_self_message.rb`).
- `Hash#default_proc=` with a lambda or nil (`lower/hash_default_proc_set.rb`). A lambda that does not take two arguments is
  not checked, unlike CRuby's TypeError. `Proc.new { }` does not make a block value natively, so the test uses lambdas.
- A Symbol block naming a String case mapping or strip (`&:upcase`, `lower/sym_block_str_case.rb`).
- `respond_to?(:call)`, `:arity`, `:parameters`, `:lambda?` and `:to_proc` of a block value. A builtin value that is not an
  object or a class answers false for the first four.
- `ScriptError` and `NotImplementedError` as classes (`lower/not_implemented_rescue.rb`). `rescue NotImplementedError` and
  `rescue Exception` now take the runtime's own NotImplementedError, as CRuby's do; a bare rescue still does not.
- `callable.call(*values)` on a block value in a program that defines its own `call`, and a kept Symbol block's `call`
  (`index_by(&:previous_names)`, `lower/blk_call_splat_own_call.rb`).

Not covered: `version_change.rb` itself (it reads `ApiVersion`, `Timeline` and Rails' `delegate`), `declarations.rb` with the
default-sort and removed filter and sort changes, and the request, document and adapter layers.

## Whole files with Rails dependencies: Wizard::Field, NavigationDestination, DiscourseEvent and seven more

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_app.rb` compiles the pinned `lib/wizard/field.rb`,
`navigation_destination.rb`, `discourse_event.rb`, `configurable_urls.rb`, `onebox/movie.rb`, `email_backup_token.rb`,
`i18n/i18n_interpolation_keys_finder.rb`, `route_format.rb`, `second_factor/bad_challenge.rb` and
`acl/mixed_target_error.rb` whole and unchanged. What they call outside themselves comes from `app_fixtures.rb`:

- `I18n.t` (the key and options, marked) and `I18n.config.interpolation_patterns`, the i18n gem's defaults.
- `SiteSetting.faq_url`.
- `Discourse`: `base_url`, `base_path`, `tos_url` and `privacy_policy_url`, a Redis of one Hash (`setex`, `get`, `del`), and
  `warn_exception` and `deprecate`, which keep what they are given for the entry to print.
- `SecureRandom.hex` as a counter's tokens, so the two runs agree.
- `Integer#day` as seconds, and the `SecondFactor` namespace.

`app_entry.rb` runs four groups:

- wizard: `Wizard::Field` and `Choice`, with and without attributes and options.
- nav: `NavigationDestination`, built with keywords and an availability block. Covers `available?`, `search_text`
  and `to_h`, the path check on static and invalid paths, and the missing-block error.
- events: `DiscourseEvent.on` with a lambda and a block, then `trigger` with positional and keyword arguments.
  Also `off`, including without a block, a failing handler with and without `continue_on_error:`, the two deprecated
  event names, and `all_off`.
- misc: `ConfigurableUrls` in an extended object, `Onebox::Movie#to_h` without a duration, and `EmailBackupToken`.
  Also `I18nInterpolationKeysFinder.find` with each interpolation form, `RouteFormat`'s patterns interpolated into
  anchored ones, and the two error classes.

4 groups in three layouts with default/stress GC (24 comparisons). The runtime and lowering gained:

- `new` with arguments and a block. The block goes to a program class's `initialize` (`lower/new_args_block.rb`). A builtin
  class's `new` with arguments and a block is refused at run time, except `Array.new(n) { }` and `Set.new(enum) { }`.
- `Regexp.union` of Regexps, Strings, an Array of them, or nothing; and `Regexp.escape` (`quote`) as CRuby escapes
  (`lower/regexp_union_escape.rb`).
- `Regexp#to_s` as `(?on-off:source)`, also for a Regexp interpolated into a String or a pattern. It used to give the inspect
  form (`lower/regexp_to_s_interp.rb`).
- `puts` of a named class or module.
- `Exception#message` of an exception whose `initialize` does not call `super`: the class's name, not nil
  (`lower/exception_message_no_super.rb`).

Not covered: `Onebox::Movie#duration` of a value (`Time.parse` of an ISO 8601 duration).

## Whole files with Rails dependencies: ThemeSettingsManager and its setting types

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_theme_settings.rb` compiles the pinned `lib/theme_settings_manager.rb` and
its `bool`, `enum`, `float`, `integer`, `string`, `icon`, `list` and `upload` subclasses whole and unchanged, with
`lib/enum.rb` for `ThemeSetting.types`. What they call outside themselves comes from `theme_settings_fixtures.rb`:

- `ThemeSetting` rows (`types`, `save!`, `update!`) kept in a `Theme`'s array instead of the database, and `Theme`'s
  `theme_fields` with `find_by`.
- `Upload` rows found by URL or id, `ThemeField` rows with `ThemeField.types`, and `Discourse.store.cdn_url`.
- `ThemeSettingsValidator.validate_value` for integers, floats, bools, enums and min/max.
- `Group::AUTO_GROUPS`, `SiteSetting.granular_anonymous_and_logged_in_groups_permissions`, and `Discourse::InvalidParameters`.
- `JSON.parse` of flat objects of strings, and `String#constantize` and `#demodulize`.

`theme_settings_entry.rb` runs five groups:

- create: `ThemeSettingsManager.create` for each type, its name, type, description and options, and an unknown type.
- values: integer, float, bool, enum and string settings read, set (creating then updating rows) and refused by the
  validator, and `cast_row_value` of the rows.
- list: group lists with `everyone` aliased to `logged_in_users` under the site setting, disallowed groups dropped on set,
  and `value_for_editing`.
- upload: upload settings read through the theme's upload fields and the CDN, set by URL, by the default's URL, by an
  unknown URL and to blank.
- checks: `has_min?` and `has_max?` (infinite bounds included), `String#json_schema` of valid and invalid JSON, and the
  `cast`s.

5 groups in three layouts with default/stress GC (30 comparisons). The runtime gained:

- A top-level constant names the top-level class of that name before a nested class of the same last name: `Enum` is
  `::Enum` beside `ThemeSettingsManager::Enum`, and `Integer` the core class beside `ThemeSettingsManager::Integer`
  (`lower/const_top_over_nested.rb`).
- `Symbol#downcase`, `#upcase`, `#capitalize` and `#swapcase` (`lower/sym_case.rb`).

`tests/mrbbc/lower/run.sh` no longer passes `MRBBC_GC_THRESHOLD` to the emitters: `scripts/mrb.rb` runs them as
mrbbc-compiled programs when they are built, and under GC stress they took tens of minutes per program.

Not covered: `ThemeSettingsManager::Objects` (it needs `SchemaSettingsObjectValidator`, `Tag` and `Category` queries).

## Whole files with Rails dependencies: JsonApiKit errors, request pieces, anchoring and URLs

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_json_api_kit_more.rb` compiles 20 more pinned `lib/json_api_kit` files whole
and unchanged, with a Ruby 3.4 reference (`parameter_name.rb` and `fieldsets.rb` use `it`):

- the error classes `Error`, `BadRequest`, `NotAcceptable`, `UnsupportedMediaType`, `Forbidden`, `InternalServerError` and
  `NotFound`, and `Request::Invalid`;
- `Request::ParameterName`, `Request::Fieldsets` and `Request::Fieldsets::Fieldset`;
- `Anchoring`, `Linkage`, `RelationshipPaths::Step` (a `Data`) and `Pagination::Profile`;
- `VersionChange::RemovedFilters` and `RemovedSorts`, `Declarations::Readable`, `RecordUrl` and `Urls`.

What they call outside themselves comes from `json_api_kit_more_fixtures.rb`: `Request::LIST` (from `request.rb`),
`MediaType::JSON_API`, `Readable`'s `PerRecord` and `PerUser`, a `Url` of an address and its parameters (without Rack's
nested query), and `String#dasherize`.

`json_api_kit_more_entry.rb` runs four groups:

- errors: each error's status, title, detail, source, type, meta and message, with and without a detail; `raise` of the
  classes with and without a message; `Request::Invalid`'s message and refusals.
- request: parameter names and their families and members, fieldsets parsed from Strings, Arrays, blanks and other values,
  and `keep`.
- paging: `Pagination::Profile`'s URLs and media type, `Anchoring.for` of Hashes, pairs, nil and empty anchors, and
  `Linkage`.
- misc: `RelationshipPaths::Step`, removed filters and sorts by type, `Readable.for` of one- and two-argument rules, and the
  current and record URLs.

4 groups in three layouts with default/stress GC (24 comparisons). The runtime gained:

- `raise Klass` and `raise Klass, message` of an exception class with its own `initialize` (`def initialize(detail = "...")
  = super`): the instance is made through that `initialize`. Classes with their own `exception`, `new`, `to_s` or
  `message` are still refused (`lower/raise_class_own_init.rb`).
- `Hash#compact` (`lower/hash_compact.rb`) and `nil.to_h`.
- An `Enumerable` module when the program does not define one, and `is_a?(Enumerable)` of Arrays, Hashes, Ranges, Sets
  and Struct instances (`lower/enumerable_is_a.rb`).

Not covered: `page/limits.rb`. Its keyword default `default: [DEFAULT, max].min` reads the keyword `max`, which mruby's
parser (and `mrbc_rb`, which matches it) compiles as a call of the method `max`, not as a read of the keyword. `Url`,
`Document::Errors` and `ErrorObject` need the `Glossary`, Rack's nested query and Rails' `delegate`.

## Whole files with Rails dependencies: FallbackLocaleList, two middlewares, DiskSpace and eight more

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_app_more.rb` compiles the pinned `lib/i18n/backend/fallback_locale_list.rb`,
`middleware/enforce_hostname.rb`, `middleware/track_view_session_id_injector.rb`, `compression/pipeline.rb`,
`site_settings/hidden_provider.rb`, `discourse_mcp/output_schema.rb`, `onebox/mixins/github_body.rb`, `group_lookup.rb`,
`nested_replies/ancestor_walker.rb`, `disk_space.rb`, `guardian/ensure_magic.rb` and `pbkdf2.rb` whole and unchanged. What
they call outside themselves comes from `app_more_fixtures.rb`. Each stand-in keeps what it is given, so the entry can print
it:

- `LocaleSiteSetting.fallback_locale`.
- Rack's header names and `RailsMultisite`'s hostnames.
- `Discourse`: the hostname, the store, and `Utils.execute_command` with canned `df` and `du` output.
- `SecureRandom.alphanumeric`, `FileUtils.rm_rf`, and compression strategies.
- `UpcomingChanges`, `DiscoursePluginRegistry.apply_modifier` and `Onebox::Engine`.
- `Group.where(...).pluck`, `DB.query`, `Upload.sum`, `OptimizedImage.sum`, `Rails.root` and `OpenSSL::KDF.pbkdf2_hmac`.

`app_more_entry.rb` runs four groups:

- web: `EnforceHostname` with an allowed, a foreign and no host; `TrackViewSessionIdInjector` with and without the
  placeholder header; and `Compression::Pipeline`'s extension, compress and decompress, including with no strategies.
- settings: `FallbackLocaleList` chains, `SiteSettings::HiddenProvider` with and without upcoming changes, and
  `DiscourseMcp::OutputSchema`'s constants and `object` (a `module_function`).
- data: `Onebox::Mixins::GithubBody` included into a class, which includes more modules from its `included` hook. Also
  `compute_body` of nil, a comment only, and long bodies; `GroupLookup`; `NestedReplies.walk_ancestors`' SQL options; and
  `DiskSpace` on local and external stores.
- guard: `EnsureMagic`'s `ensure_*!` through `method_missing` (passing, failing, with arguments, unknown names) and
  `Pbkdf2.hash_password`.

4 groups in three layouts with default/stress GC (24 comparisons). The runtime gained:

- `include` runs the module's `self.included(base)` and `extend` its `self.extended(obj)`, after the module is in place
  (`lower/module_included_hook.rb`).
- `String#unpack` and `unpack1` of `H` and `h` (hex digits, either nibble first) (`lower/unpack_hex.rb`).

Not covered: `post_action_result.rb`, whose `require "has_errors"` the CRuby reference would have to resolve.

## Whole files with Rails dependencies: JsonApiKit request contracts and inputs, VaryMiddleware and more

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_site_more.rb` compiles 26 pinned files whole and unchanged:

- `JsonApiKit`: `request/collection.rb`, `request/individual.rb`, `request/family/other.rb`, the contracts
  `request/contract/{collection,individual,relationship,related_resource,to_one_relationship}.rb`, the inputs
  `request/input/{collection,individual,related_resource,relationship,to_one_relationship}.rb`,
  `declarations/relationship/to_one.rb` and `default_sorts.rb`.
- `discourse_id.rb`, `discourse_lograge.rb`, `tag_localization_creator.rb`, `vendored_assets.rb`, `flag_query.rb`,
  `smtp_provider_overrides.rb` and `dsa/appeal_instructions.rb`.
- `markdown_endpoint/vary_middleware.rb`, `sidekiq/suppress_user_email_errors.rb`, `gc_stat_instrumenter.rb` and
  `request_tracker/rate_limiters/user.rb`.

What they call outside themselves comes from `site_more_fixtures.rb`:

- `JsonApiKit::Request` with `Contract` (its five concerns as marker modules, an `errors` list and a base
  `check_filter_name`), `Input` (`with_defaults`, `contract_parameters`), `Family`, `Linkage::ToOne`, `Document` classes,
  `Declarations::Relationship` and `DefaultSorts::History`.
- `SiteSetting`, `GlobalSetting`, `Rails.root`, `Discourse::NotFound`, `Guardian`, `TagLocalization.create!`,
  `RequestConstraint`, `Jobs`, `GC.stat` (two canned readings) and `RequestTracker::RateLimiters::Base`.

`site_more_entry.rb` runs three groups:

- kit: which concerns each contract includes, `Contract::Individual#check_filter_name` on local and nested paths, each
  input's contract class and parameters (`Input::Collection` and `Input::Relationship` add the default sort only when none
  is given, and memoize it per resource class), `Family::Other`, `Request::Individual#id` and `Relationship::ToOne`'s
  linkage and documents.
- site: `DiscourseId.provider_url` with a blank and a set URL, `Dsa::AppealInstructions`, the SMTP overrides,
  `VendoredAssets.path`, `FlagQuery`'s registry, `DiscourseLograge.custom_payload` (with `**extras.compact`) and
  `TagLocalizationCreator.create` with a missing tag and a refused user.
- rack: `VaryMiddleware` with and without the vary flag and an existing `Vary` header in any case, `SuppressUserEmailErrors`
  by retry count and worker class, `GCStatInstrumenter.instrument` and the user rate limiter by cookie.

3 groups in three layouts with default/stress GC (18 comparisons). The runtime gained a Symbol block that names a method
the program defines on a core class or on Object (`reject(&:blank?)` on Strings) (`lower/sym_proc_core_reopen.rb`).

Errors whose message differs between mruby and CRuby (calling a private method, a missing keyword) print only their class.

## Whole files with a TSort, a Date and a Mail stand-in: the rate-limiter stack, the email validator and two more

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_rt.rb` compiles the pinned `lib/request_tracker/rate_limiters/stack.rb`,
`validators/email_address_validator.rb`, `site_settings/dependency_graph.rb` and `json_api_kit/api_version.rb` whole and
unchanged. What they call outside themselves comes from `rt_fixtures.rb`. The CRuby reference loads the real `tsort` and
`date` first; the native build gets a Tarjan `TSort` and a civil-date `Date` instead, so the same files meet two
implementations and must print the same bytes:

- `TSort` (`tsort`, `strongly_connected_components`, `Cyclic`) and `Date` (`iso8601`, ordering, `hash`, `Date::Error`),
  with a `future?` against a fixed today (2026-12-18) on both sides.
- `Mail::Address#decoded` and its parse errors, and `JsonApiKit::BadRequest`.

`rt_entry.rb` runs three groups:

- stack: `Stack` appends, prepends and inserts around a limiter, `include?`, `active_rate_limiter` over request and cookie,
  the `RuntimeError` of an unknown anchor, and `method_missing` refusing a name the Array does not answer.
- email: `EmailAddressValidator.valid_value?` on 16 inputs (local part and domain at their limits, an encoded word, a
  decoder that answers nil or raises, nil and an Integer) and its two regexps.
- settings: `DependencyGraph` order, `dependents`, `reverse_dependencies` (also a scalar and a nil dependency),
  `change_behavior`, the `CircularDependency` message for a three-cycle; and `ApiVersion` parsing, ordering, `eql?`, `hash`,
  `between?`, `<=>` with a non-version, the seven `NotADate` inputs and the messages of its error classes.

The Ruby 3.3 reference prints a Hash as `{"a"=>1}` and mrbbc as `{"a" => 1}`, so the entry prints Hashes through `to_a`.

`Stack` forwards other names to its Array through `method_missing`: `size`, `first` and `map(&:to_s)` are called on it, and
`frobnicate` is the NoMethodError of a name the Array does not answer.

`PlaintextMentions` scans with `to_enum(:scan, re).map { Regexp.last_match.dup }`; its group (mentions) runs eight texts
(a mention at the start, after punctuation, inside an address, with `-`, `_` and a trailing `_`, nil and empty), the known
usernames, a `known_usernames:` argument, mentions turned off, and `unicode_usernames` on. The fixtures give `User`,
`SiteSetting`, `ERB::Util`, `UrlHelper`, `PrettyText::Helpers` and `Discourse.base_path`.

## Misc whole files

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_misc.rb` compiles `json_api_kit/page/limits.rb`, `json_api_kit/bad_parameter.rb`,
`validators/objects_setting_validator.rb`, `second_factor/actions/confirm_email.rb`, `middleware/missing_avatars.rb` and
`disk_cache_eviction.rb` whole and unchanged (with `json_api_kit/error.rb` and `bad_request.rb`), and compares six groups with CRuby
in three value layouts and default/stress GC (36 checks). `misc_fixtures.rb` supplies Discourse.base_path, I18n.t, a schema validator,
the second-factor Base, Rails.root and FileUtils.rm_f, and a JSON.parse stand-in (CRuby loads the real json). The driver prepares a
scratch directory per run (an avatar-less `public/`, a `cache/` of five files with fixed mtimes). Hashes are printed through `to_a`
because the Ruby reference is 3.3. The eviction group found `min_by(n)`, now in the runtime (`tests/mrbbc/lower/array_min_by_count.rb`).

## Batch 3

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_batch3.rb` compiles `middleware/default_headers.rb`, `middleware/processing_request.rb`
and `backup_restore/factory.rb` whole (three groups, 18 checks) against CRuby. `batch3_fixtures.rb` supplies Rails' default headers,
SiteSetting, `Hash#except` and the BackupRestore classes the factory builds. It found the Set splat bug (`except(*SET)` kept every key).

## Batch 4

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_batch4.rb` compiles `xml_cleaner.rb`, `email/poller.rb`,
`admin_dashboard/reports/resolved_report.rb`, `seed_data/admin_dashboard_sections.rb`, `json_api_kit/adapter/definition.rb` and
`theme_store/directory_importer.rb` whole (six groups, 36 checks) against CRuby. `batch4_fixtures.rb` supplies the dashboard table,
the importer base class and FileUtils.mkdir_p / cp_r. Strings with non-ASCII text are printed as bytes (the runtime's `inspect`
escapes them). It found the `/u` regexp and `Dir.glob(base:)` gaps.

## Batch 5

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_batch5.rb` compiles the seven pagination `Direction` and `Nulls` files of
`json_api_kit/adapters/active_record` whole (two groups, 12 checks) against CRuby: the `case` factories and their errors, `==`,
`eql?` and `hash` (a Direction as a Hash key), and the SQL fragments. Only the `Adapter` base class is a fixture.

## Batch 6

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_batch6.rb` compiles `seed_data/admin_dashboard_reports.rb`,
`admin_dashboard/reports/mounter.rb`, `email_templates_finder.rb`, `reviewable/editable_fields.rb` and `sidekiq_logster_reporter.rb`
whole (five groups, 30 checks) against CRuby. `batch6_fixtures.rb` supplies the report table, SiteSetting, the registry, Discourse's
errors, Reviewable's Collection and Item, a Logster recorder and an Enumerable stand-in (the runtime has none for program classes).
The sidekiq group found that an exception made by `new` and not raised had a backtrace.

## Batch 7

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_batch7.rb` compiles fourteen files of `json_api_kit/adapters/active_record` whole
(`pagination/paginator.rb` with `Forwards` and `Backwards`, `empty_page.rb`, `around.rb`, `row.rb`, `order/position.rb`,
`page/window.rb`, `page/per_owner.rb`, the four `page/requested/*`, `query/collection.rb`; five groups, 30 checks) against CRuby.
`batch7_fixtures.rb` supplies an Order (ascending or descending, one segment), Cursor and Window over a plain Array of Integers, the
Query and Requested bases (the real Requested uses `it`), limits and anchors. It found that `KeyError` was not a class.

## Batch 8

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_batch8.rb` compiles `migration/base_dropper.rb`, `column_dropper.rb`,
`table_dropper.rb`, `badge_posts_view_manager.rb`, `admin_dashboard/reports/layout_updater.rb`, `stylesheet/manager/scss_checker.rb` and
`validators/pop3_polling_enabled_setting_validator.rb` whole (six groups, 36 checks) against CRuby. `batch8_fixtures.rb` supplies a DB
that records the SQL it is given (the heredocs are compared byte for byte), the report table and registry, Theme's query chain,
SiteSetting, I18n and the e-mail settings validator; `ref_lib/net/pop.rb` is an empty stand-in for the net-pop gem on the reference's
load path. `mrbbc_discourse_validators.rb` leaves the POP3 validator to this test.

## Batch 9

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_batch9.rb` compiles `onebox/normalizer.rb`, `highlight_js.rb` and `faker/discourse.rb` whole
(three groups, 18 checks) against CRuby. `batch9_fixtures.rb` supplies HTMLEntities, Sanitize, Onebox::Helpers, the vendored-assets
directory (a scratch directory the driver prepares with language files), the multisite and global settings, a Digest::SHA1 stand-in and
Faker::Base; `ref_lib/faker.rb` is an empty stand-in for the faker gem on the reference's load path. The `highlight` group found the
GC-stress bug in `host_class` (a host error was not rescued).

## Batch 10

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_batch10.rb` compiles `final_destination/connector.rb`, `topic_retriever.rb`,
`json_api_kit/version_change/declarations.rb` and `json_api_kit/resource.rb` whole (four groups, 24 checks) against CRuby.
`batch10_fixtures.rb` supplies Socket and Addrinfo.ip, a redis, the embedding lookups, the declaration classes the version change
builds, and the Resource's (empty) included modules and Edition.

## Batch 11

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_batch11.rb` compiles `plugin/metadata.rb` and `auth/result.rb` whole (six groups, 36
checks) against CRuby. Both define their accessors with a splatted constant. `batch11_fixtures.rb` supplies JSON.load_file,
ActiveSupport's `truncate`, `ends_with?`, `in?` and `with_indifferent_access`, and the user, group, associated-group and
name-suggester classes. `Auth::Result` found that equal Hashes were distinct keys.

## Batch 12

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_batch12.rb` compiles `discourse_connect_base.rb`, `has_errors.rb`, `post_action_result.rb`
and `rake_helpers.rb` whole (six groups, 36 checks) against CRuby. `batch12_fixtures.rb` supplies durations, Rack's query codec,
Base64, CGI, an HMAC stand-in, ActiveModel::Errors and Rails.env. It found that `raise object, message` was a TypeError.

## Batch 13

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_batch13.rb` compiles four validators (emoji picker pinned groups, integer setting,
stripped length, censored words), `distributed_memoizer.rb`, `embed_mode_handler.rb`, `rate_limiter/limit_exceeded.rb` and
`request_tracker/rate_limiters/base.rb` whole (eight groups, 48 checks) against CRuby, with the stand-ins of `batch13_fixtures.rb`.
The four validators are left out of `mrbbc_discourse_validators.rb`'s count.

## Batch 14

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_batch14.rb` compiles two validators (unicode username allowlist, user password),
`bot_user.rb`, `theme_resolver.rb`, `json_api_kit/path.rb`, `group_self_membership.rb`, `unread.rb` and
`request_tracker/rate_limiters/health_check.rb` whole (eight groups, 48 checks) against CRuby, with the stand-ins of
`batch14_fixtures.rb`. The two validators are left out of `mrbbc_discourse_validators.rb`'s count.
