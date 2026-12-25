# Discourse closed-world audit

Source: the production boot discovery (`scripts/discourse-discover.sh`, RAILS_ENV=production, pinned commit in
`worlds/discourse/PIN`, overlays 0001 and 0002). The boot returns (`entry_returned: true`, no failure), but the manifest
records `closed_world: false`: it lists what was compiled and loaded, not what is closed.

Regenerate the figures with `ruby scripts/discourse-closed-world-audit.rb build/discourse-discovery/manifest.json`.

Reproducing the boot (checked 2026-12-11 at the pin): `scripts/discourse-discover.sh --prepare-only` (needs GitHub), then a
Ruby 4.0.7 install (the Gemfile's `ruby "~> 4.0.0"`; ruby-build's 4.0.7 definition is absent, so use a local copy with the
tarball's checksum), `bundle install` with `BUNDLE_WITHOUT=development:test` into `build/discourse-discovery/gems`, PostgreSQL with
a `discourse` role and database (`config/database.yml` production), and Redis. Two default gems are older than the lock
(`json`, `digest`, plus `date`, `io-console`, `net-http`, `net-protocol`, `pp`, `prism`, `strscan`, `timeout`, `uri`): the
discovery entry activates `json` before Bundler, so install the locked versions into the system gem home. The run then
writes `manifest.json` with the counts above.

## What the boot compiles

- 8,898 source files: 4,009 are Discourse's own (`app`, `lib`, `config`, `plugins`), and the rest are gems and the Ruby
  standard library.
- 12,991 eval-generated compilations at 167 distinct call sites. None comes from Discourse's own code.

## Where the eval comes from

| Source (gem) | eval compilations |
|---|---:|
| activerecord | 6,092 |
| rss | 2,276 |
| activesupport | 1,762 |
| dry-initializer | 445 |
| actionview | 411 |
| highline | 363 |
| rake | 203 |
| actionpack | 134 |
| bundler | 115 |
| concurrent-ruby | 71 |
| railties | 41 |

ActiveRecord's association builders and ActiveSupport's code generator account for most of these. They define methods
at load time from strings, which the closed-world model refuses (no `eval`, no late method definition).

## Constructs in Discourse's own compiled files

Occurrence counts by text match, so they are approximate: comments and strings are counted too.

| Construct | Occurrences |
|---|---:|
| `eval` (incl. `instance_eval`, `class_eval`) | 70 |
| `define_method` | 92 |
| `binding` | 39 |
| `const_get` / `const_missing` | 13 |
| dynamic `send` / `__send__` | 11 |
| `method_missing` | 5 |

## What this means

- The core Discourse code is not where the closed world fails. Most of the blocking evals are in gems that Discourse
  loads at boot: ActiveRecord, ActiveSupport, and their metaprogramming.
- A closed build therefore needs either those gems' load-time definitions replaced by static code, or the Discourse
  boot path cut below them. Neither is in scope for the current mrbbc work.
- The 1,121 regex-literal sites in Discourse's files are not a blocker by themselves (Onigmo covers them), but they need
  the regex runtime to pass their own tests.

## The whole Gemfile world, lowered statically

`bundle exec ruby tests/bc2cpp/mrbbc_discourse_census.rb` (the default `--world gemfile` once `scripts/discourse-discover.sh` has
written its manifest) compiles every Ruby file the production boot loads as one closed program and lowers it with `--report-all`.
Measured 2026-12-22 with Ruby 4.0.6 (the lockfile names 4.0.7):

- 8,698 files (about 1.1 million lines) in the list; 1 does not compile (`English.rb`, which aliases global variables).
- 50 refusals in 36 of 162,923 functions; the largest kinds are a block passed to a builtin, mostly
  `ObjectSpace.each_object` (12), the bodies of `class << self` (about 12 over several forms), `alias` in a block whose class is
  chosen at run time, as `ActiveSupport::Concern`'s `prepended` (10), and socket calls (7).

The first measurement had 35 files that did not compile and 121 refusals in 69 of 146,475 functions. The emitter forms the gems
needed are behind `mrbc_rb --mruby41` (`tests/bc2cpp/mrbbc_gem_forms.rb`); the lowering gained numbered captures past `$9`,
`$-w`, `$>`, reads of `$,` and `$\`, a program method named `send` called with nothing, a `return` in a block inside a `->`
lambda, `format` with keywords and `Kernel#Hash`.

**What this does not show.** It is the lowering's up-front refusals only. No binary was built and the boot was not run: the
43 native extensions are left out, the boot's eval-generated compilations (12,991 above) are not reproduced, closed constants are
off (the program defines `const_missing`), and anything refused only at run time is not counted. ActiveRecord still stops partway
as a closed program (below).

## cext production-mode refusals: triage

The cext2mrbgem converter (`tools/cext2mrbgem/convert_mrbgem.rb`, since removed: the CRuby layer covers its corpus) refused
15 gems of the production set with `NOT BUILDABLE`. The recorded run output is in the scratchpad of the triage session
(per-gem `REFUSALS.txt`); no committed manifest holds it. The counts below are from the converter at the time of triage,
on each gem's extension directory, with the recorded count (from the first run, which passed the gem root) in
parentheses where it differs.

Categories: (a) a C API symbol or builtin the converter had no entry for (its `api_map.json`) and the runtime could provide;
(b) a build step the driver does not run; (c) eval-generated or dynamic code the closed-world audit cannot see; (d) an
unsupported feature or a converter design limit (state threading, VALUE truth tests, C++ or libxml callbacks, rb_block_call).
No refusal in this set is category (c): the eval-generated code above is in the Discourse boot, not in the extensions.

| Gem | Refusals (recorded) | Dominant reasons | Category | Status |
|---|---:|---|---|---|
| bigdecimal | 85 (85) | helper needs mruby state (macro-decorated or file-scope callers, Balloc) | d | documented |
| cbor | 168 (168) | rb_rescue2 with a VALUE data array; Data_Wrap_Struct; state threading | d (a for 4) | documented |
| cgi | 15 (50) | recorded run passed `ext/cgi`, so `Init_cgi` was not found (b); from `ext/cgi/escape`: rb_call_super, rb_prepend_module, rb_extend_object (a/d), VALUE truth tests (d) | b, a, d | b fixed by input; rb_cvar_get added to api_map (a) |
| digest | 218 (221) | T_MASK and rb_digest_metadata_t (a, type macros); helper state threading (d) | a, d | rb_obj_clone added (a); rest documented |
| erb | 1 (12) | `ruby_malloc_size_overflow` (a); the rest was the recorded `ext/erb` root (b) | b, a | b fixed by input; one a left |
| io_console | 72 (345) | recorded run passed the gem root (b); from `ext/io/console`: rb_io_wait, rb_scan_args, rb_yield (a/d), rb_w32_* and ractor/fiber headers (Windows and CRuby-only, d) | b, a, d | b fixed by input; rb_const_remove added (a) |
| landlock | 11 (11) | `bin/safe_exec_helper.c` is a separate program the extconf builds, its RLIMIT_* constants are not in api_map; `rb_reserved_fd_p`, `NUM2PIDT`, a seccomp constant | b, a | documented; the helper build is not run by the driver |
| mini_racer | 67 (70) | C++ V8 embedding (`mini_racer_v8.cc`), helper state threading | d | rb_hash_size_num added (a); rest documented |
| nokogiri | 94 (94) | libxml2 callbacks and handler invokers (d); rb_cEncoding, rb_str_split, rb_block_proc, ruby_strdup (a) | d, a | documented |
| oj | 181 (183) | helper state threading (d) | d | documented |
| openssl | 464 (469) | OpenSSL library surface (OBJ_*, RSA_*, no mruby binding) (d); rb_attr, rb_str_catf, rb_block_call (a/d) | d, a | rb_str_new4 and rb_check_array_type added (a); rest documented |
| prism | 24 (24) | Init-level state threading (d); rb_enc_find (a) | d, a | documented |
| racc | 15 (66) | recorded run passed the gem root (b); from `ext/racc/cparse`: rb_block_call, rb_catch, rb_iter_break (d), rb_ary_subseq (a) | b, d, a | b fixed by input |
| smarter_json | 1 (1) | rb_hash_bulk_insert at file scope (needs state) | d | documented |
| stackprof | 63 (63) | profiler VM internals: rb_tracepoint_*, rb_profile_frames, postponed jobs (no mruby equivalent) | d | documented |

**Category (b) was an input error, not a driver gap.** The recorded run passed the gem root for cgi, erb, racc and
io_console. Their `extconf.rb` lives in a subdirectory (`ext/cgi/escape`, `ext/erb/escape`, `ext/racc/cparse`,
`ext/io/console`), and the removed `tools/cext2mrbgem/run_corpus.sh` already passed that directory. A re-run from it would
remove the `Init_<name>` refusal and most of the rest. The landlock helper is the one real (b) left: the driver converts only the
extension, not `bin/`.

**Api-map additions (category a), verified at the time by `tests/cext2mrbgem/run.sh` check 2zzz50 (its fixture,
`api_gap_entries`, removed with the converter):** `rb_str_new4` (alias of `rb_str_new_frozen`), `rb_obj_clone`,
`rb_check_array_type`, `rb_hash_size_num`, `rb_ary_resize`, `rb_cvar_get`, `rb_const_remove` (value lost, as with
`rb_ivar_set`). Each maps to a function the fork's headers declare. Refusals removed in the current counts, by mapping:
cgi -1 (rb_cvar_get), digest -3 (rb_obj_clone), io_console -2 (rb_const_remove), mini_racer -3 (rb_hash_size_num),
openssl -5 (rb_str_new4 x3, rb_check_array_type x2); the rest unchanged.

**Not fixed, and why.** The remaining (a) items need either a new runtime function (`rb_extend_object`,
`rb_prepend_module` with class-argument handling, `rb_block_call`, OpenSSL bindings) or a converter design change
(state threading for file-scope callers). Those are larger than a triage fix and are left as documented.

### google-protobuf: a converter crash, not a timeout

`google-protobuf` is not in the 15 refused gems. The recorded log for it (`google_protobuf.log`) is empty, so the
timeout cannot be attributed from recorded data. A fresh conversion of its `ext/google/protobuf_c` (44,545 lines of
C and headers, 11 `.c` files) on this host did not time out. It stopped after **327 s** with:

```
internal: overlapping edits at 2815 (RuntimeError)   (convert_mrbgem.rb:1078, Edits#apply, from write_outputs)
```

The failing file is `defs.c` (1,292 edits). The refusal marker `/* BC2CPP-MRBGEM REFUSED: DescriptorPool_mark */` is a
zero-width insertion at 2815, inside the rewritten span 2768..2933 of the `{ "Google::Protobuf::DescriptorPool", NULL,
NULL }` entry of a file-scope type table. `apply` rejects any edit that starts inside another edit's span. The same
pattern occurs for `Descriptor` and `FileDescriptor`. This is a converter bug in how refusal markers are placed inside a
type-table initializer. It is not fixed here: correcting it changes the edit model, and the converter's test suite has
no fixture for it. The gem's own C compile was not measured, so the question "our step or the gem's compile" is answered
for the conversion only: our step fails in about 5.5 minutes before it reaches the gem's compile.

## Native coverage of Discourse's own files

`tests/bc2cpp/mrbbc_discourse_census.rb` lowers every `lib/**/*.rb` of the pin one file at a time. On 2026-12-09: 1,060
files, all compiled to RITE; 223 lower with no refusal; 13,840 refusals in 4,671 of 15,755 functions (580 are mrbbc's own:
mruby core methods it does not lower yet; the rest are calls into other Discourse files, CRuby core and the gems).

A file that lowers with no refusal can still fail when it runs. The files below are compiled whole and unchanged, and their
output is compared with CRuby (`tests/mrbbc/discourse/README.md` lists the cases):

| Test | Files |
|---|---|
| `mrbbc_discourse_profiler.rb` | `method_profiler.rb` (overlay 0001) |
| `mrbbc_discourse_production.rb` | `middleware/anonymous_cache.rb` (overlay 0002; compared: `build_cache_key`) |
| `mrbbc_discourse_csp.rb` | `content_security_policy/default.rb`, `content_security_policy/builder.rb` (production path: every page's policy; the only change is their two `require` lines, removed from the native program; with `csp_fixtures.rb` for Rails, ActiveSupport, SiteSetting/GlobalSetting, Discourse and EmbeddableHost, and an ActionDispatch recorder) |
| `mrbbc_discourse_numeric.rb` | `color_math.rb`, `base62.rb`, `gaps.rb` |
| `mrbbc_discourse_text.rb` | `text_cleaner.rb` |
| `mrbbc_discourse_utils.rb` | `browser_detection.rb`, `content_buffer.rb` |
| `mrbbc_discourse_onpdiff.rb` | `onpdiff.rb` |
| `mrbbc_discourse_more.rb` | `mobile_detection.rb`, `http_user_agent_encoder.rb`, `markdown_linker.rb` |
| `mrbbc_discourse_lookup.rb` | `version.rb`, `timeline_lookup.rb`, `plugin/filter.rb`, `plugin/filter_manager.rb`, `second_factor/auth_manager_result.rb`, `onebox/file_type_finder.rb` |
| `mrbbc_discourse_segmenter.rb` | `tiny_japanese_segmenter.rb` |
| `mrbbc_discourse_rails.rb` | `image_sizer.rb`, `slug.rb`, `enum.rb`, `notification_levels.rb`, `trust_level.rb` (with an ActiveSupport stand-in and SiteSetting/I18n/Emoji/CGI fixtures) |
| `mrbbc_discourse_validators.rb` | 30 of `validators/*.rb` (with the ActiveSupport stand-in and SiteSetting/I18n/Category/UserNameSuggester fixtures) |
| `mrbbc_discourse_services.rb` | `top_menu.rb`, `theme_metadata.rb`, `acl/permissions.rb`, `onebox/domain_checker.rb`, `markdown_endpoint/emoji_converter.rb`, `truncate_logs_formatter.rb` (with SiteSetting/UpcomingChanges/Discourse/Emoji/ActiveSupport fixtures) |
| `mrbbc_discourse_json_api_kit.rb` | 26 of `json_api_kit/**/*.rb`: the `Name` kinds and the `VersionChange` declarations, name changes, converters and existing values (with ActiveSupport fixtures; a Ruby 3.4 reference) |
| `mrbbc_discourse_app.rb` | `wizard/field.rb`, `navigation_destination.rb`, `discourse_event.rb`, `configurable_urls.rb`, `onebox/movie.rb`, `email_backup_token.rb`, `i18n/i18n_interpolation_keys_finder.rb`, `route_format.rb`, `second_factor/bad_challenge.rb`, `acl/mixed_target_error.rb` (with I18n/SiteSetting/Discourse/SecureRandom fixtures) |
| `mrbbc_discourse_theme_settings.rb` | `theme_settings_manager.rb` and its `bool`, `enum`, `float`, `integer`, `string`, `icon`, `list` and `upload` subclasses (with `enum.rb` and ThemeSetting/Theme/Upload/validator fixtures) |
| `mrbbc_discourse_json_api_kit_more.rb` | 20 more of `json_api_kit/**/*.rb`: the error classes, `Request::Invalid`, `ParameterName`, `Fieldsets` and `Fieldset`, `Anchoring`, `Linkage`, `RelationshipPaths::Step`, `Pagination::Profile`, `RemovedFilters` and `RemovedSorts`, `Declarations::Readable`, `RecordUrl` and `Urls` (with Request/MediaType/Url fixtures; a Ruby 3.4 reference) |
| `mrbbc_discourse_app_more.rb` | `i18n/backend/fallback_locale_list.rb`, `middleware/enforce_hostname.rb`, `middleware/track_view_session_id_injector.rb`, `compression/pipeline.rb`, `site_settings/hidden_provider.rb`, `discourse_mcp/output_schema.rb`, `onebox/mixins/github_body.rb`, `group_lookup.rb`, `nested_replies/ancestor_walker.rb`, `disk_space.rb`, `guardian/ensure_magic.rb`, `pbkdf2.rb` (with Rack/Discourse/Group/DB/OpenSSL fixtures) |
| `mrbbc_discourse_site_more.rb` | `json_api_kit/request/collection.rb`, `request/individual.rb`, `request/family/other.rb`, the five `request/contract/*` and five `request/input/*` subclasses, `json_api_kit/declarations/relationship/to_one.rb`, `json_api_kit/default_sorts.rb`, `discourse_id.rb`, `discourse_lograge.rb`, `tag_localization_creator.rb`, `vendored_assets.rb`, `flag_query.rb`, `smtp_provider_overrides.rb`, `dsa/appeal_instructions.rb`, `markdown_endpoint/vary_middleware.rb`, `sidekiq/suppress_user_email_errors.rb`, `gc_stat_instrumenter.rb`, `request_tracker/rate_limiters/user.rb` (with Contract/Input/SiteSetting/Guardian/Jobs/GC fixtures) |
| `mrbbc_discourse_rt.rb` | `request_tracker/rate_limiters/stack.rb`, `plaintext_mentions.rb`, `validators/email_address_validator.rb`, `site_settings/dependency_graph.rb`, `json_api_kit/api_version.rb` (with TSort, Date, Mail and BadRequest stand-ins; the reference uses the real `tsort` and `date`) |
| `mrbbc_discourse_misc.rb` | `json_api_kit/page/limits.rb`, `json_api_kit/bad_parameter.rb`, `validators/objects_setting_validator.rb`, `second_factor/actions/confirm_email.rb`, `middleware/missing_avatars.rb`, `disk_cache_eviction.rb` (with Discourse, I18n, schema-validator, Rails.root and FileUtils fixtures and a small JSON.parse stand-in; the reference uses the real `json`; the driver prepares a scratch directory with fixed mtimes) |
| `mrbbc_discourse_batch3.rb` | `middleware/default_headers.rb`, `middleware/processing_request.rb`, `backup_restore/factory.rb` (with Rails config, SiteSetting and BackupRestore class stand-ins) |
| `mrbbc_discourse_batch4.rb` | `xml_cleaner.rb`, `email/poller.rb`, `admin_dashboard/reports/resolved_report.rb`, `seed_data/admin_dashboard_sections.rb`, `json_api_kit/adapter/definition.rb`, `theme_store/directory_importer.rb` (with an in-memory dashboard table, the importer base and FileUtils stand-ins; the driver prepares a scratch directory) |
| `mrbbc_discourse_batch5.rb` | `json_api_kit/adapters/active_record/pagination/direction.rb` and its `ascending`/`descending`, `pagination/nulls.rb` and its `first`/`last`/`undeclared` (with an Adapter base-class stand-in; value equality, `hash` keys, the `case` factories and their ArgumentError) |
| `mrbbc_discourse_batch6.rb` | `seed_data/admin_dashboard_reports.rb`, `admin_dashboard/reports/mounter.rb`, `email_templates_finder.rb`, `reviewable/editable_fields.rb`, `sidekiq_logster_reporter.rb` (with an in-memory report table, SiteSetting, registry, Discourse errors, Reviewable's Collection/Item, a Logster recorder, and a small Enumerable stand-in) |
| `mrbbc_discourse_batch7.rb` | the JSON:API ActiveRecord adapter's `pagination/paginator.rb` (`Forwards`, `Backwards`), `empty_page.rb`, `around.rb`, `row.rb`, `order/position.rb`, `page/window.rb`, `page/per_owner.rb`, `page/requested/{after,before,first,around}.rb`, `query/collection.rb` (with an Order, Cursor and Window over a plain Array, the Query and Requested bases, limits and anchors: next/previous cursors forwards and backwards, a probe window, the cursor and segment errors) |
| `mrbbc_discourse_batch8.rb` | `migration/base_dropper.rb`, `column_dropper.rb`, `table_dropper.rb` (their `<<~SQL` heredocs with `$rcr$` and interpolation, byte for byte, against a DB that records the SQL), `badge_posts_view_manager.rb`, `admin_dashboard/reports/layout_updater.rb`, `stylesheet/manager/scss_checker.rb` (against a recording relation chain), `validators/pop3_polling_enabled_setting_validator.rb` (`rescue *CONST`, `begin/rescue/else` memoized; the reference gets an empty `net/pop`) |
| `mrbbc_discourse_batch9.rb` | `onebox/normalizer.rb` (a private `method_missing` and `respond_to_missing?`, `end_with?(*suffixes)`), `highlight_js.rb` (a `rescue Errno::ENOENT` in a `filter_map` block, a heredoc, a class-level cache; against a scratch directory of language files), `faker/discourse.rb` (with HTMLEntities, Sanitize, Onebox::Helpers, Faker::Base stand-ins; the reference gets an empty `faker.rb`) |
| `mrbbc_discourse_batch10.rb` | `final_destination/connector.rb`, `topic_retriever.rb`, `json_api_kit/version_change/declarations.rb` (anonymous `**` forwarding, block passing), `json_api_kit/resource.rb` (a shared resource cache, `Class.new(KeyError)`; with Socket/Addrinfo, redis, embedding and declaration-class stand-ins and empty included modules) |
| `mrbbc_discourse_batch11.rb` | `plugin/metadata.rb` and `auth/result.rb` (`attr_accessor(*FIELDS)` of a constant, two of the generated accessors overridden, `public_send` of a computed writer name, `retry`, `defined?(@ivar)`; with JSON.load_file, ActiveSupport methods, user, group and name-suggester stand-ins) |
| `mrbbc_discourse_batch12.rb` | `discourse_connect_base.rb` (`attr_accessor(*ACCESSORS)`, `public_send` of computed names, signed payloads, heredoc errors), `has_errors.rb` with `post_action_result.rb` (`raise Rollback.new, message`), `rake_helpers.rb` (format strings, `ENV`); with Base64, CGI, Rack query, HMAC, errors and Rails.env stand-ins |
| `mrbbc_discourse_batch13.rb` | `validators/emoji_picker_pinned_groups`, `integer_setting`, `stripped_length`, `censored_words` validators, `distributed_memoizer.rb`, `embed_mode_handler.rb`, `rate_limiter/limit_exceeded.rb`, `request_tracker/rate_limiters/base.rb` (with I18n, Emoji, ActiveModel::EachValidator, WordWatcher, redis, DistributedMutex and Request stand-ins) |
| `mrbbc_discourse_batch14.rb` | `validators/unicode_username_allowlist` and `user_password` validators, `bot_user.rb`, `theme_resolver.rb`, `json_api_kit/path.rb` (`==`, `alias eql?`, `hash`, `protected`), `group_self_membership.rb`, `unread.rb`, `request_tracker/rate_limiters/health_check.rb` (after `base.rb`); with model, redis-like store and guardian stand-ins |

The other tests (`mrbbc_discourse.rb`, `_email`, `_parts`, `_auth`, `_referrer`, `_site`, `_host`) extract single methods with
Prism and replace their Rails dependencies with named fixtures. That is 163 whole files; most of them are among the 223 that lower cleanly.
Most of the remaining clean files are the rest of `json_api_kit`, onebox engines, service steps and the validators that
query models, which need ActiveRecord or Rails to run. None of this is a Discourse boot.

## Self calls of Object methods in the world

Measured on the single-program world of lib and app (`mrbbc_lower --report-all`, `--report-owners`). The lowerer refused 181 self
calls of Object's methods (`new` 160, `send` 8, `hash` 4, and others). They are refused because the name is defined somewhere in
the program, and the lowerer does not track which class a call's self belongs to.

- `--report-owners` (commit 6d395080, e5073260) prints, per method, its owner class and superclass, with the function id the
  refusals name (`mrb_m<id>`). Superclass `?` means an expression or an unresolved name.
- Owner-chain lift (commit 5542b578): a self call of `new` or `hash` is lowered as Object's method when the owner's chain is known
  (program classes ending at Object, no mixin), no class on it defines the name, and no class defining the name inherits from the
  owner. A probe that lifts matches CRuby under `mrbc-run`; one that overrides in a subclass stays refused.
- Dynamic names resolved in class scope: a `define_method` name is a pattern, the literal, or the pieces of an interpolation
  (`"visit_#{tag}"` is `visit_*`) read from the STRING/STRCAT run that builds it (name_pattern). A call whose name is a variable
  is `*`. A pattern blocks a lift only when it matches the name.
- Superclasses: a constant path (`ActionController::Base`) is recorded whole and matched against program classes by its end.
  A module is in no superclass chain. A `class << self` body counts as its class.
- Result on the world: 98 of the 181 lift (97 `new`, 1 `hash`); 83 Object-method refusals remain, and the refusal set has no
  new entries. The remaining 83 are the variable-named `define_method` calls (33 sites) and the superclasses that are
  expressions (`Struct.new`) or unresolved names.

- Variable `define_method` names and expression superclasses: `name_pattern` now tracks a block parameter of a literal
  `each` (including constant arrays of literal symbols/strings) and a method parameter whose call sites pass literals,
  expanding each concrete name into `dm_names`. `pending_super` records `Struct.new(...)` and `Data.define(...)` as
  `Struct` and `Data` (external superclasses) rather than `?`.
- Self Object methods: `owner_chain_clear` (closed world only; disabled in `--module` mode) now also lifts `send`,
  `__send__`, `public_send`, `format`, `sprintf`, `method`, `nil?`, `object_id`, `equal?`, `eql?`, and `respond_to?`
  alongside `new`, `hash`, `class`, `dup`, `clone`, `freeze`, `frozen?`, `is_a?`, `kind_of?`, and `instance_of?`. `eql?`
  on self also lowers when undefined (including in `--module` mode).
- Remaining: cross-file dynamic method-return lists (such as `Discourse.filters`) and general expression superclasses
  beyond `Struct.new` / `Data.define`.

## Gaps the whole-file tests found

Runtime and lowering gaps met while compiling whole files. Fixed ones are listed so the next batch does not look for them.

- Fixed: `Comparable` is a module of the runtime. A class that includes it and defines `<=>` gets `<`, `<=`, `>`, `>=` and `==`
  (a `<=>` of nil is `false` for `==` and CRuby's `comparison of A with B failed` for the relations; `between?` already
  used the operators). `JsonApiKit::ApiVersion` includes it.
- Fixed: `prepend` and `unshift` on an Array when the program defines a `prepend` or `unshift` of its own (`Stack#prepend`
  forwards to its Array). The program's method is found first; the Array's builtin answers the rest.
- Fixed: `reject(&:one?)` and `select(&:all?)` (a Symbol block of an Array's `one?` and `all?`).
- Fixed: a builtin-named call (`size`, `first`, `map { }`, `sort`) on an instance of a plain program class whose class has
  `method_missing` reaches it, as in CRuby (Object's public methods, such as `to_s` and `class`, do not; Kernel's private
  functions, such as `select`, do). The call site asks the runtime (`mrbbc_mm_wanted`) before running the builtin, only in
  a program that defines `method_missing`, on an explicit receiver with no keywords or splat. The forward itself needed
  three more pieces: `send(name, *args, &block)` with a nil block runs the zero-argument builtins by the runtime's table and
  about 25 builtins of one argument (lowered per site) and, with a block, an Array's `map`, `each`, `select`, `reject`, `find`,
  `any?`, `all?`, `each_with_index`, `flat_map`, `partition`, `filter_map` and `count` in the runtime (a Hash's and a Range's
  `map`, `each`, `select` and `reject` are lowered); and `respond_to?(name)` of an
  Array, a Hash or a String answers from CRuby's method-name tables (any other builtin name is still refused).
  Not covered: a forwarded name outside those lists is a refusal at run time (`send of the builtin method ... is not lowered
  yet`), as before.
- Fixed: `recv.to_enum(:m, args).map { }` and `.each { }` (the Enumerator is consumed at once by that call, which the lowering
  checks) runs `m` with the block, so `str.to_enum(:scan, re).map { Regexp.last_match.dup }` sees `$~` of each match;
  `map` collects the block's values (`mrbbc_enum_map`), also for a program method that yields several values.
  `MatchData#dup` copies the match. `PlaintextMentions` is in the batch now.
- Fixed: a `to_enum` / `enum_for` value kept in a variable or passed on is an Enumerator object of the runtime (builtin class
  `Enumerator`, `enumobj_new` in `mrbrt.c`; the program's own Enumerator class, when it defines one, is still used). It keeps
  the receiver, the name and the arguments, and runs the method when consumed: `each` and `map` call it with the block as the
  immediate form does (so `$~` is each match's and side effects interleave with the block, also on a second `each`), and
  the other Enumerable methods (`to_a`, `first`, `take`, `select`, `each_with_index`, `with_index(1) { }`, `inject`, `zip`,
  `include?`, `Array(e)`, `[*e]`, ...) run on the Array of the values, the method run to its end first (`enumobj_collect`).
  Fixed (Fibers): `next`, `peek` and `rewind` run the producer in a Fiber (`enumobj_next`, kept in the Enumerator's `fib`; the
  Fiber's block yields each value out), one value at a time, so the producer's side effects interleave with the consumer's and
  an endless producer works; the end is `StopIteration` (kept in `fin`, so every `next` after it raises again until `rewind`).
  `first`, `first(n)`, `take(n)`, `take_while`, `find` / `detect`, `include?`, `any?` and `all?` with a block walk the producer
  (`enumobj_walk`: a block made of a C function that breaks out of the producer once the answer is known, so its `ensure`
  clauses run as CRuby's) instead of collecting it; `each_with_index`, `with_index(offset)`, `with_object`, `each_slice(n)` and
  `each_cons(n)` stream it into the block, and without a block are another Enumerator over it (`enumobj_derive`); `lazy` is an
  `Enumerator::Lazy` over the producer (a Lazy also has `each_with_index` / `with_index` stages); `each` without a block is the
  Enumerator, `entries` is `to_a`; `[1].to_enum(:each_slice, 2)` and the other builtin producers (`each_cons`, `each_with_index`,
  `each_char`, `each_byte`, `each_line`, `reverse_each`, `each_index`, `each_key`, `each_value`, `each_pair`, `times`; an
  Array, Hash, Range, Set, String, Integer or another Enumerator as the receiver) are lowered (`enumbi_run`).
  Still open: the other Enumerable methods (`map`, `select`, `sort_by`, `zip`, ...) collect the producer first, so they do not
  end on an endless one; `size` is nil as CRuby's for a `to_enum` without a size block, and `to_enum(:m) { size }` (a size
  block) is not lowered; `StopIteration#result` is not set; a blockless `each_slice` / `each_cons` / `each_with_index` of an
  Array is the Array of the slices, which has no `next`.
- Fixed: `min_by(n)` and `max_by(n)` with a block on an Array or a Hash (`DiskCacheEviction.evict` keeps the oldest n files with
  `files.min_by(evict_count) { File.mtime(f) }`): the n least or greatest by block value in `sort_by`'s order, `nil` as the plain
  form, a negative n is ArgumentError. CRuby's order of equal keys is unspecified, so the test uses distinct keys. A program's own
  `min_by(n)` is still found first (`tests/mrbbc/lower/array_min_by_count.rb`).
- Fixed: a Set splatted (`except(*EXCLUDED_HEADERS)`, `[*set]`, `f(*set)`) gives its elements, as CRuby's splat calling `to_a`; it
  was the array of the Set itself (`tests/mrbbc/lower/splat_set.rb`).
- Open: `delegate :empty?, to: :records` and `delegate :slice, :merge, to: :to_h` (`json_api_kit/included.rb`,
  `service/base/raw_params.rb`) need a `Module#delegate` that calls `define_method` with a computed name; mrbbc refuses it for a
  builtin-named method (`slice`, `empty?`): the call sites are already bound to the builtin, so only a static `def` of the name
  in the program (or a lowered `delegate` macro that expands to one) can make them dispatch. Not done.
- Not run here: `json_api_kit/document/contents.rb` uses `it`, which needs a Ruby 3.4 reference (the container has 3.3).
- Fixed: a `/.../u` regexp literal (`Regexp.new(src, flags, "u")`: UTF-8, the default) is accepted; `XmlCleaner::INVALID_CHARACTERS`
  is one (`tests/mrbbc/lower/regexp_u_flag.rb`). `Regexp#options` of it lacks CRuby's FIXEDENCODING bit (16): not modelled.
- Fixed: `Dir.glob(pattern, base: dir)` with and without a block (`ThemeStore::DirectoryImporter`): the matches of `dir/pattern`
  with the `dir/` prefix dropped (the `host_fs` case of `tests/bc2cpp/mrbbc_uv.rb`). Other keywords of `Dir.glob` (`flags:`, `sort:`) are not lowered.
- Open: `image_processing/output_file.rb` needs `Tempfile.create` and `IO.copy_stream`, which the runtime does not have.
- Not run here: `json_api_kit/adapters/active_record/columns.rb` and `columns/all.rb` use `it` (a Ruby 3.4 reference is needed).
  `nulls/undeclared.rb` and the `Direction` classes are refused by the census alone (they call each other) and lower in the
  family's world: a census refusal of a method another file defines is not a gap.
- Fixed: `Exception#backtrace` and `backtrace_locations` of an exception made by `new` and not raised are `nil` (CRuby's); the
  runtime gave the one-element stand-in Array to every exception (`SidekiqLogsterReporter` reads `ex.backtrace` of one). `new` marks
  the object (`unraised`), a raise of it clears the mark; `set_backtrace` still wins (`tests/mrbbc/lower/exception_unraised_backtrace.rb`).
- Note: the runtime does not give a program's class `Enumerable#map` / `count` / `first`: a world compiles mruby's `mrblib/enum.rb`
  (a program that includes Enumerable without it gets NoMethodError). The batch-6 fixtures carry a three-method stand-in.
- Not run here: `service/base/step.rb`, `only_if_step.rb` and `transaction_step.rb` (the step uses `it`; Ruby 3.4 reference).
- Fixed: `KeyError` is a class of the runtime (an IndexError): `Hash#fetch` raised it by name but a program's `rescue KeyError` or
  `raise KeyError` was a NameError (`Order#compatible_with?` rescues it). The message of `fetch` stays the pinned mruby's
  ("Key not found: :a"; CRuby's is "key not found: :a") (`tests/mrbbc/lower/key_error_class.rb`). `StopIteration` is the same
  kind of gap (raised by name, no constant); not changed here, since the runtime looks it up as a program-defined class.
- Not run here: the pagination files that use `it`, `delegate` or `define_method` (`cursor.rb`, `keyset.rb`, `keyset/key.rb`,
  `order.rb`, `order/segment*.rb`, `predicate.rb`, `predicate/term.rb`, `scan.rb`, `window.rb`, `numbered_rows.rb`, `page_per_owner.rb`,
  `page/requested.rb`); the batch-7 fixtures stand in for them.
- Note: a fixture that calls `respond_to?(:to_a)` on a builtin is refused (`respond_to? of a builtin method is not lowered yet`); the
  batch-8 relation fixture matches with `case` on Hash and Array instead. No runtime gap was found by batch 8.
- Fixed: under GC stress (`MRBBC_GC_THRESHOLD=1`) a host error (`Errno::ENOENT` of `File.read`, `File.size`, `Dir.children`, ...)
  was not rescued by any clause: `host_class` made the new `Errno::X` class with `gc_alloc` and only then asked for `SystemCallError`
  (`builtin_cls` may allocate), so a collection freed the unregistered class. The superclass is looked up first now. Batch 9's
  `highlight` group (a `rescue Errno::ENOENT` in a block, run with stress GC) is the regression guard.
- Fixed: `attr_accessor(*FIELDS)` (and `attr_reader`, `attr_writer`) of a constant assigned a literal Symbol or String Array
  (`plugin/metadata.rb`, `auth/result.rb`). The accessors are still defined at run time from the Array the constant holds then
  (`mrbbc_attr_dyn`); the lowering now counts the literal names as the program's (`hint_const_attr_names`), so a call of a
  builtin-named one (`metadata.name`) looks a method up first. A constant mutated or reassigned so that a builtin name was not hinted
  is refused at run time as before, never bound to the builtin (`tests/mrbbc/lower/attr_const_names.rb`,
  `tests/mrbbc/lower/rterr/attr_const_mutated.rb`). Run-time names need `--sym-names`, as before.
- Fixed: `Hash#eql?` compared by identity, so equal Hashes were distinct keys (`uniq`, `-`, `&`, `|`, lookups, `eql?`); `Auth::Result`
  dedupes associated groups with `uniq` (`tests/mrbbc/lower/hash_eql_keys.rb`).
- Fixed: `raise object, message` of an exception object (`raise ActiveRecord::Rollback.new, errors.join(...)`) was a TypeError; it
  raises a copy of the object with the message (`Exception#exception`), and a class with its own `exception`, `to_s` or `message` stays
  refused (`tests/mrbbc/lower/raise_object_message.rb`).
- Note: reopening a core exception class (`class StandardError`) is refused ("reopening a core class StandardError is not lowered
  yet"); the batch-12 fixture defines `blank?` on Object instead.
- Note: reopening a constant assigned `Struct.new(...)` with `class Name` does not reach the same class (`def self.x` there is not
  found on it); the batch-13 fixture writes a plain class. Not looked into.

## Build time of the dynamic-name paths

A dynamic-name `send` or a `method_missing` guard used to lower a branch per builtin name at every site (about 1,650 IR lines a
site; 41 sites took 4.3 s to build, 0.85 s with none). Name tables in the runtime replace those branches: the zero-argument
names (`mrbbc_send_zero_dyn`), the one-argument names (`mrbbc_send1_dyn`: operators, reflection, the String and Array builtins
of `mrbbc_str_one`, accessors, `push`, `<<`, `join`, `start_with?`, `key?`, `count`, `take` and the predicates, each through the
runtime function the lowering calls for it) and an Array's iterators (`mrbbc_enum_named`: `map`, `each`, `select`, `reject`,
`find`, `any?`, `all?`, `count`, `flat_map`, `filter_map`, `partition`, `each_with_index`, `sort_by`, `group_by`, `min_by`,
`max_by`). 41 sites: 70,859 IR lines and 4.3 s before, 9,249 lines and 1.6 s now. Still lowered per site: a Hash's, Range's and
Set's `map`, `each`, `select` and `reject` with a block (four branches). `sort_by` is stable here; CRuby's is not (its order for
equal keys is unspecified).

## String eval from compiled units (prototype)

A closed program compiles no code at run time, but the strings a boot gives `class_eval` and `module_eval` are fixed templates
with interpolated names (ActiveRecord's association builders, ActiveSupport's code generator). The prototype compiles those
strings ahead of time and has `class_eval(String)` look them up.

```
bundle exec ruby tests/bc2cpp/mrbbc_eval_units.rb                      # accessors, nested, miss, chain, singleton, anon: 42 checks
ruby scripts/mrbbc-eval-units.rb discover program.rb -o units.json     # run under CRuby, record (class, source)
ruby scripts/mrbbc-eval-units.rb discover --interp program.rb -o units.json   # the same in nfcast-rb: no CRuby
ruby scripts/mrbbc-eval-units.rb generate units.json -o units.rb       # MRBBC_EVAL_UNITS: "Class\0source" => lambda
# compile units.rb before program.rb
```

- `generate` writes each source as a block of its class (`Model.class_eval { def a; end }`, and `Model.instance_eval { }` for
  instance_eval). The lowering sees the defs as the program's own, so calls of methods that only exist after the eval
  (`m.name = ...`) lower, which they could not before. The lambda takes the receiver class (`|k|`).
- `class_eval`, `module_eval` (with `file`, `line` too) and `instance_eval` of a class look the pair (key, source) up in
  `MRBBC_EVAL_UNITS` (`mrbbc_eval_string`) and run the lambda; the call's value is the block's. The key is the class's name,
  `s:Name` for instance_eval (a unit that defines class methods), and `#<anon:N>` for an anonymous class (Class.new, Module.new,
  Struct.new, Data.define): N is the order the program made its anonymous classes in (`MClass.anon_id`), which a boot repeats.
  Its unit is `k.class_eval { }` on the lambda's argument, as no constant names the class. A source with no unit is the old
  `NotImplementedError`, with a note naming the key when the table exists.
- **Discovery without CRuby** (`discover --interp`): the runtime, with `MRBBC_EVAL_RECORD=FILE` set (nfcast-rb is the runtime
  linked into a host, so the hook is the runtime's), writes each string without a unit to FILE and answers nil, and the run goes
  on. The driver iterates to a fixed point: generate the units of the strings so far, lower them with the program, run it in
  nfcast-rb (tier off), add the new strings; stop when a run records nothing. A string reached only after an earlier one
  defined a method (`chain.rb`: the second is under `if method_defined?(:first)`, the third calls the second) is found on a
  later round, one per round at worst; 20 rounds at most. The lowering of a round that does not have every string yet would
  refuse the program's calls of the methods the strings define, so the driver sets `MRBBC_LOWER_UNKNOWN_SENDS=1`: such a
  call is looked up at run time (NoMethodError) and the next round, which has the methods, lowers it. The program must exit
  cleanly in the last round. Each round costs a lowering and an interpreted run (about a second for a small program).
- Not yet: the strings are not compiled at build time by the interpreter itself (the driver generates source and re-lowers; an
  in-process "compile this String" in nfcast-rb would avoid the rounds, but the lowering and the interpreter's module are
  whole-program, so a string cannot be added to a running module); `eval` of a String, `instance_eval` of an object that is not a
  class, a source that reads the caller's locals or its own file and line, and a source made after the boot are not units; a unit
  is found by exact text, so a boot that makes different strings from run to run misses; an anonymous class's key depends on the
  order of the program's anonymous classes (a boot that makes them in another order misses, safely); `discover --interp` of
  an anonymous class also needs the program to behave the same when the first rounds' evals answer nil.

### The units of the recorded Discourse boot

`scripts/mrbbc-eval-units.rb manifest build/discourse-discovery/manifest.json -o units.json` takes the strings from the
discovery's manifest instead of a run: 9473 units of the boot's 11932 distinct (class, string) pairs, in seconds. A string's
constants and class variables belong to the class it is evaluated in, which a unit's block is not in, so
`scripts/eval_unit_scope.rb` spells them out (`FROZEN_EMPTY_ARRAY` to `::ActiveRecord::QueryMethods::FROZEN_EMPTY_ARRAY`, `@@x` to
`class_variable_get`), from the constants the world's sources define and the boot's ancestors. Left out, and still a
NotImplementedError when reached: strings of an anonymous class (1593: ActiveSupport's code generator, dry-initializer), those
that define a class, module or constant (746, mostly `rss`), and those of files the world leaves out (120). A constant that only
`const_set` or an extension defines is not in the sources: its name is left as it is, and is found at the top level or is a
NameError.

With them, a build of the first 700 files of the world passes `i18n`, ActiveSupport's `SafeBuffer` and notifications and `psych`, and stops
at `OpenSSL::PKey::PKeyError`: `openssl/pkey.rb` runs before `openssl.rb`, whose `require 'openssl.so'` starts the extension. The
source list needs each extension at the place the boot loaded it.

### Baking the evals at build time (world image)

The evals need not run at start-up. The boot runs once, at build time, in `nfcast-rb` with the units in the program; the
world image taken when the entry method starts holds the classes and the methods the strings defined, and the compiled program
restores it and starts at the entry, so no `class_eval` call and no lookup of `MRBBC_EVAL_UNITS` runs at start-up. The unit
bodies are still compiled into the program (the image refers to them by id), so the strings must still be found first.

```
ruby scripts/mrbbc-eval-units.rb discover --interp app.rb -o units.json && ruby scripts/mrbbc-eval-units.rb generate units.json -o units.rb
cat units.rb app.rb > combined.rb
bundle exec ruby scripts/mrbbc-world-image.rb combined.rb -o app.img --entry run --ir app.ir --embed app_img.c
# build the program from app.ir with app_img.c linked in
```

`tests/bc2cpp/mrbbc_eval_bake.rb` does this for a boot that prints a line, evaluates generated accessors with `class_eval`, and
evaluates a string inside `Class.new { }`: the baked program prints what CRuby prints without the boot's own line, and the
same program built without the image prints it too. Limits: the image is taken in value layout 8 (another layout takes it from
the compiled program, `scripts/mrbbc-world-image.rb`); the program needs an entry method (`run`) that the boot ends by calling;
what a world image cannot hold (the runtime refuses it, with a reason) cannot be baked; and it is tried only on a small program,
not on Rails.


## Closed-world source list of a gem boot

A closed program has every file it runs compiled in, in load order; `require` and `require_relative` of a compiled program
are no-ops (`mrbbc_require`), so `$0`, `__FILE__` and the path a `require_relative` names do not matter to it. The list of
files comes from CRuby running the boot:

```
ruby scripts/mrbbc-gem-sources.rb ENTRY.rb [--gem-home DIR] [-o sources.txt] [--report] [--no-prelude]
bundle exec ruby tests/bc2cpp/mrbbc_gem_sources.rb      # a fake gem directory in a tmpdir: 36 checks
```

The tool runs ENTRY under CRuby (a subprocess; `--gem-home` sets `GEM_HOME` and `GEM_PATH`), records the `$LOADED_FEATURES`
delta of the run (a hook loaded with `-r`, written at exit, so a boot that fails is an error and not a short list) and writes
the `.rb` files of it, one absolute path a line, in the order CRuby finished loading them (a file after the files it
requires: definitions first), then ENTRY. `--report` prints what it left out and why. Files CRuby loaded before the hook
(rubygems, `monitor.so`, `rbconfig` ... at start-up) are not in the delta at all.

The files it leaves out, a table in the script's header (`MrbbcGemSources::EXCLUDES`, decided by what
`tests/mrbbc/runtime/mrbrt.c` implements):

| Pattern | Reason |
| --- | --- |
| not `.rb` (`.so`, `.bundle`) | a native extension is not Ruby source; what the program needs of it must be a runtime builtin |
| stdlib `set.rb` | the runtime has Set (`BC_SET`) |
| stdlib `monitor.rb` | the runtime has Monitor and MonitorMixin (`BC_MONITOR`, `BC_MONITOR_MIXIN`) |
| `securerandom.rb` (stdlib or the gem) | the runtime has SecureRandom |
| `random/formatter.rb` | `Random::Formatter`, which securerandom includes; the runtime's SecureRandom does not need it |
| `rubygems.rb`, `rubygems/**`, `rubygems_*.rb`, `bundled_gems.rb`, `bundler.rb`, `bundler/**` | the host Ruby's loader; a compiled program has no gem paths |
| `did_you_mean`, `error_highlight`, `syntax_suggest`, `rbconfig.rb` (stdlib) | host diagnostics and configuration CRuby loads for itself |

Not left out: **`singleton.rb`**. The runtime has no `Singleton` (no such name in `mrbrt.c`), so CRuby's file is compiled like
a gem's; `forwardable.rb`, `logger`, `timeout.rb` and `json/*.rb` are not provided either. A file the program needs and the
runtime lacks should be a refusal that `mrbbc_lower --report-all` names, not a silent drop. One caveat of the order:
`$LOADED_FEATURES` puts a required file before its requirer, while CRuby runs a requirer's statements before a `require` in
the middle of it; a boot that depends on that must be checked by running the program.

ActiveSupport 8.1.4.1 (`require 'active_support'` and `core_ext/object/blank`, entry `boot.rb`, gems installed to a
directory): 56 files are loaded, 53 of them from gems (`securerandom` among them) and 3 from CRuby's stdlib (`set.rb`,
`random/formatter.rb`, `singleton.rb`). The list has 53 files plus the entry: the tool leaves out `securerandom.rb`,
`random/formatter.rb` and `set.rb`, and keeps `singleton.rb` (a file the earlier hand-made list had dropped).

### MODULE in a block

`module X ... end` inside a block (`File.open(__FILE__) do |f| ... rescue IOError; module PathAttr ...` in logger's
`log_device.rb`) is lowered: the module is a constant of the block's lexical scope (its cref: the enclosing class or module
body, else the top level), not of the block's self, and its body runs with self the module (`mrbbc_module_lex`). A `module`
or `class` in a method body is a syntax error in Ruby; a `module` in a block of a `class << obj` body is still refused (the body takes no MODULE, and the
scope has no static class); `class` in a block is still refused too.

## ActiveSupport as a closed program: where the boot stands

The first Rails slice is `require 'active_support'` and `active_support/core_ext/object/blank` (8.1.4.1), the files from
`scripts/mrbbc-gem-sources.rb` (56 loaded under CRuby, 53 kept), run in `nfcast-rb` by `discover --interp`. Under CRuby the
boot makes 37 string-eval calls; with `ActiveSupport.eager_load!` and `ActiveRecord.eager_load!` 679 files load and 254 are made.

- **Lowering:** 17 refusals in 12 of 706 functions at the start of this work, 4 in 3 of 715 now: `singleton_class` as a value
  (`singleton_class.attr_accessor`, `singleton_class.redefine_method`, 3 sites) and `undef_method` in the `class << self` body of
  `singleton.rb`.
- **`MRBBC_LOWER_LENIENT=1`:** the lowering replaces a refused instruction by a run-time NotImplementedError naming the refusal
  (`mrbbc_refused`), so code that never runs does not stop the build. It is for discovery (a refusal in a run path then shows
  at run time); a production build is not lenient.
- **Run-time gaps found by the boot, in order, all fixed:** `::Object` and `Object::Object` (also `::Module`, `::Class`,
  `::Comparable`); the `RUBY_ENGINE`, `RUBY_VERSION`, `RUBY_PLATFORM`, `RUBY_PATCHLEVEL`, `RUBY_ENGINE_VERSION`,
  `RUBY_RELEASE_DATE`, `RUBY_COPYRIGHT` and `RUBY_DESCRIPTION` constants (a CRuby 4.0 answer); `Module#<`, `<=`, `>`, `>=` and
  `<=>` on classes and modules; `undef` of a builtin the class inherits (`undef :freeze`); reopening `Module` and `Class` (their
  instance methods are found for every module and class value, after the singleton methods and before Object's);
  `deprecate_constant` (a no-op); and `autoload` / `autoload?` with an explicit receiver or a plain self call (nil).
- **The closed world prelude** (`tests/mrbbc/runtime/closed_world_prelude.rb`): the methods of CRuby's core that a closed
  program answers in Ruby, compiled FIRST. `scripts/mrbbc-gem-sources.rb` puts it first in the list (`--no-prelude` leaves it out).
  `scripts/mrbbc-eval-units.rb discover` takes a sources list (a `.txt`, the entry last) as well as one file: `--interp` compiles
  every file of it (units first), the CRuby discovery runs only the entry (CRuby's own core has the real methods; the prelude's
  no-op `autoload` would break its loading). It holds `Module#autoload` / `autoload?` and Object's private ones (no-ops: every
  source is compiled in), so `ActiveSupport::Autoload#autoload`'s `super` reaches a method. The lowering keeps its native
  `autoload_noop` for a program without the prelude. The runtime answers `super` in a program's `included`, `extended`,
  `prepended`, `inherited`, `method_added` ... natively (nil), so those hooks need no prelude method.
- **Run-time gaps fixed after that, in the order the boot hit them** (each has a `tests/mrbbc/lower` test with a CRuby `.want`,
  except the fileno one, which needs the host I/O layer):
  1. `Fiber[:key]` and `Fiber[:key] = v` (Ruby 3.2 fiber storage; I18n's `Base#config`): a Hash in the fiber object, a new
     fiber starts with a copy of its creator's (`fiber_storage.rb`). `Fiber.respond_to?(:[])` is true.
  2. `File::BINARY`, `File::SHARE_DELETE` (0) and the `File::FNM_*` flags, which need no host header (Logger's `MODE_TO_OPEN`;
     `file_fixed_consts.rb`).
  3. `fileno` of a File read whole (no host I/O layer: its content is in memory): IOError, which is what Logger's
     `File.new(f.fileno, path:)` probe rescues. With the libuv layer a File has a real descriptor, and `File.new(fd, ...)` is
     then the next thing that probe needs (not tried).
  4. `super` from a program's `included` / `extended` / `prepended` / `inherited` / `method_added` and the other hook methods
     (ActiveSupport::Concern#included): a no-op, nil (`super_module_hooks.rb`). Not done: the runtime does not CALL a program's
     `inherited` or `method_added` when a class is made or a method defined (the test calls them by hand), and `prepend` of a
     module with a `prepended` hook is a lowering refusal.
  5. `undef_method :x` in a `class << obj` body (singleton.rb's `undef_method :extend_object`): lowered like `remove_method`
     (`mrbbc_undef_singleton`), and an undef of a builtin name (the Module and Object ones, `extend_object` ...) only records the
     name as undefined (`sclass_undef_method.rb`); `Foo.extend(M)` still works after `undef_method :extend_object`.
  6. `Module#instance_method`, `public_instance_method`, `Method#unbind`, `UnboundMethod#bind` and `bind_call` (a new builtin
     class `UnboundMethod`; `ActiveSupport::Delegation`'s `public_instance_method(m).parameters`). A program's methods are found; a
     builtin's name is NotImplementedError, an undefined or (for the public form) private one NameError
     (`instance_method_unbound.rb`).
  7. `Method#dup` and `clone` (and UnboundMethod's): a copy. `core_ext/object/duplicable.rb` probes
     `Object.instance_method(:duplicable?).dup` (CRuby 3.4's answer: it works).
- **Alias of a builtin, and the three gaps after it (the boot now completes):**
  8. `alias` / `alias_method` of a builtin method the program does not define (`alias_method :blank?, :empty?` in `Array`,
     `Hash`, `Set`, `Symbol`): the new name is a method entry whose id is `MRBBC_ALIAS_ID_BASE` + an index of a runtime table of
     old names (`alias_builtin_id`); a call (`mrbbc_native_user_call`) runs the builtin by the old name on the receiver through
     the by-name tables `mrbbc_send_zero_dyn` (no argument) and `mrbbc_send1_dyn` (one); another argument count is a
     NotImplementedError. The lowering marks the new name native (`sh.native_names`) when its old name is a builtin name or no
     program method, so each site looks it up at run time and `send`, `method`, `respond_to?` find it (`alias_builtin.rb`).
     Not done: an alias of a builtin that takes a block or two or more arguments (`alias_method :collect, :map`).
  9. Reopening `Time` (`class Time; def blank?; false; end; end`): `Time` joins the value classes `class X` reopens, and a self
     call inside such a method is the core method (`reopen_time.rb`).
  10. A self call of a builtin's name inside a reopened core class when the program defines that name for another class
      (`empty?` in `String#blank?` while `Foo#empty?` exists): the call is looked up on self at run time like an explicit call,
      so the core method answers (`core_self_builtin_defined.rb`).
  11. A constant of a reopened core class read in its methods (`class String; BLANK_RE = /.../; def blank?; BLANK_RE.match?(self)`):
      the lexical scope walk now finds the builtin classes, which are not in the class registry (`core_class_const.rb`).
- **Where the boot stands now: it COMPLETES.** `scripts/mrbbc-eval-units.rb discover --interp` records 33 string-eval units in
  3 rounds (round 1 stops at I18n's `load_path`, round 2 at the unit that needs `Time`, round 3 runs to the end), and the native
  program built from the units and the 55-file list prints `[true, true, "8.1.4.1"]`, equal to CRuby's
  (`tests/bc2cpp/mrbbc_activesupport_boot.rb` with `ACTIVESUPPORT_GEMS` set: 4 checks pass).
- **Not done:** the runtime does not call a program's `inherited` or `method_added`; a `prepended` hook; one-argument or block
  aliases of builtins as above.
- **Not done:** the test `tests/bc2cpp/mrbbc_activesupport_boot.rb` (skips without `ACTIVESUPPORT_GEMS`, the directory of
  `gem install --install-dir`) runs the whole flow; it passes (see above).


## ActiveRecord as a closed program: refusals

Program names (the `SEND of method 'X' is not lowered yet`, blockless iterator and non-core `SSEND ... is not defined by the
program` lines), measured on the 678-file ActiveRecord 8.1.4.1 list (192 refusals in 150 functions).

- **Cause of almost all of them: the source list, not the lowerer.** The list is what `require "active_record"` loads (plus
  `ActiveSupport.eager_load!` and `ActiveRecord.eager_load!`). Both leave `ActiveRecord::Base`, `Persistence`,
  `ConnectionAdapters::ConnectionPool`, `abstract/schema_definitions.rb`, `Transaction`, `Column`, `SchemaCache`, the
  association builders and others as unresolved autoloads, so no file of the list defines `save`, `with_connection`,
  `defined_for?`, `touch_attributes_with_time`, `configs_for`, `disallow_raw_sql!`, `strict_loading_violation!`,
  `set_primary_key`, `validates_length_of`, `within_new_transaction`, `_run_*_callbacks`, ... The caller is in the list and the
  callee is in no file of it. A boot that also references the constants (walk `ActiveRecord.constants` recursively with
  `const_get`, depth 4, after the two `eager_load!`s) loads 237 AR files instead of 142 (839 list entries) and all those
  refusals go (the `abstract/schema_definitions.rb` ones too). The list builder is the boot's, not the lowering's: it should do
  that walk.
- **Fixed in the lowerer:** a call with keyword arguments or a block of a name that only a computed-name `define_method` or
  `define_singleton_method` defines (`model.after_create callback, if: :saved_changes?`; ActiveModel's `after_#{callback}`) was
  refused though the same call without them was looked up at run time (`dyn_dm_call`); now both are
  (`dm_dyn_name_kw_block.rb`, run with `--sym-names`). A blockless `times`, `each_byte`, `each_char`, `each_line` whose value is
  kept (`length.times.reduce({}) { }`, `e = 3.times`) is the runtime's Enumerator (`mrbbc_to_enum`) (`enum_blockless_kept.rb`);
  only the earlier, consumed forms were lowered.
- **Result:** on the same 678-file list the lowerer now refuses 116 (was 192; most of the drop is the computed-name change: a
  call of a name no file defines, with a block or keywords, is looked up at run time and raises NoMethodError when nothing
  answers, as the call without them already did, so a missing file shows as a run-time NoMethodError and not as a refusal);
  on the walked 839-file list it refuses 144 of 15,649 functions, and the program-name refusals of this group are gone but the
  `to_enum` ones below, the closed-world limits and the other agents' core names.
- **Not done: `to_enum`/`enum_for` with keyword arguments** (`to_enum(:in_batches, of: @of, ...)`, `enum_for(:find_each, start: s)`,
  Pathname#find's `to_enum(__method__, ignore_error: x)`: 5 sites). The Enumerator keeps the positional vector; running its method
  needs the call with the keyword flag, which only the lowered program's `mrbbc_user_call_kw` makes (the runtime has no way to
  call it). It needs the Enumerator to keep the flag and `mrbbc_enum_each` a kw call hook.
- **Deliberate closed-world limits (host or gem not in the program):** `perform_later` (ActiveJob is not in the list:
  `DestroyAssociationAsyncJob < ActiveJob::Base`), `Socket::getaddrinfo`, `Addrinfo#pfamily/ip?/unix?` and `sysread/syswrite`
  (`_nonblock`) of drb and openssl's buffering (the socket and openssl C extensions: IO natives the program does not define),
  `Kernel.system` of `run_cmd`, `BigDecimal()` (the bigdecimal C extension, `valid_bigdecimal`).
- **Core names (the other agents' groups, listed so none is lost):** self calls of `superclass`, `ancestors`, `cover?` (a module
  prepended to Range), `wday/year/sec/min` (DateAndTime modules), `dirname`/`chmod` of `File.atomic_write` (a self call in a
  `def File.x`), `entries`, `rewind`, `format`, `const_get`, `method_defined?`, `allocate`, `attr_reader`/`attr_accessor` of a computed
  name in the `initialize` of a `Module` subclass (SecurePassword).

### ActiveRecord as a closed program: self calls and class bodies

The 678-file ActiveRecord 8.1.4.1 source list (`scripts/mrbbc-gem-sources.rb`) had 192 refusals; the self calls of names the
program does not define and the `class <<` bodies were about 70 of them. What was fixed (in `tools/mrbbc/mrb_lower.cpp`, with a
`tests/mrbbc/lower` test each):

- **A self call of a core class's public method** that the program does not define (`superclass`, `ancestors`, `allocate`,
  `wday`, `year`, `sec`, `min`, `entries`, `real`, `sysread`, `private_constant`, `method_defined?` ... in a module's method,
  a `Class.new` block or a class method) used to be refused for every mruby builtin name. It is lowered as the explicit call on
  self (`SendMode::kSelf`): the core method answers, and a self of a class without it raises NoMethodError, as CRuby's
  (`self_call_class_names`). Kernel's private functions (`format`, `raise` ...) stay refused (they are no method of a receiver),
  except a zero-argument `format` (`Kernel#format` would be an ArgumentError, and the program's `format` is the answer).
- **`g_loads_code`**: a program that calls `require`, `require_relative`, `load` or `autoload` anywhere was "not closed", so every
  other undefined self call (`pfamily`, `unix?`, `ip?`, `syswrite_nonblock`) was refused. `require`, `require_relative` and
  `autoload` are no-ops of the compiled program (every source is compiled in), so only a self call of `load` counts now, and the
  other names raise NoMethodError when the call runs (`rterr/self_call_undefined_closed`). A body with keyword parameters keeps the
  refusal only for a self call without arguments (a keyword default's read of an earlier keyword is a self call in mruby).
- **Calls in a `class << obj` body** (`class << self; delegate :a, to: :b; ruby2_keywords :m; silence_redefinition_of_method :x`):
  the body's self is the object (R0), not its singleton class, so a call that `sclass_call` does not lower itself is lowered as
  an explicit call on `mrbbc_singleton_class(self)` (`sclass_singleton_call`; `sclass_self_macro`). `define_method`, `require`,
  `raise` ... keep their own lowering.
- **`class << Const`**: at the top level, or in `class Const`, it is a `class << self` body of that class (`sclass_self`: its
  SETCONST, CLASS and MODULE are of the class's singleton class, its scope is "Const::<<"): `Time`'s `ZoneOffset` table of
  `time.rb` (`sclass_const_target`). `class << obj; end` with an empty body has no EXEC after the SCLASS.
- **`$/`, `$-0`** read "\n" (frozen) until the program assigns them (`mrbbc_getglobal`); **a symbol with a NUL byte**
  (Timeout's `:"\0__detached_thread__"`) is interned with the NUL as the two bytes C0 80 (`symbol_nul`; `String#to_sym` does the same at run time, and a symbol's `to_s`,
  `name`, `inspect` and `size` give the NUL back: see "Small gaps closed").
- **Not done**: `to_enum(:m, key: v)` (keywords to an Enumerator: Pathname#find, `in_batches`) is still refused by `lower_send`
  (two sites): the runtime's Enumerator keeps the arguments as an Array and has no keyword flag for the call;
  `validates_length_of` is not defined because ActiveModel::Validations' `validations/*.rb` (a `Dir[...]` glob require) is not in
  `sources_ar.txt` (the boot did not load them), a source-list issue, not a lowering one: the call is now a NoMethodError at run time.
  (The tool misses nothing: see "Small gaps closed", the last bullet.)

### Small gaps closed

- **`retry` in a rescue clause of a begin/rescue/ensure** (ActiveRecord's `with_raw_connection`): the rescue-inside-ensure
  lowering (`rescue_ensure_shape`) lets the rescue region leave to the first pc of the body (`base_exit_ok`), and the dispatch of
  the rescue region enters the body's region again (the label before its protect call); the ensure clause does not run on a
  retry, as in CRuby. Also with an else clause, and a `retry` in a method body's rescue with an ensure (`retry_ensure`,
  `retry_ensure_else`).
- **`String#to_sym` / `intern` of a String with a NUL byte**: `mrbbc_intern` stores the NUL as C0 80, as the lowering does for a
  symbol literal; `sym_string` (to_s, name, id2name, every String made of a symbol), `inspect` and `size` decode it, so the
  symbol round-trips (`sym_nul`; the two `rterr/symbol_*_nul` refusals are gone).
- **`Method#[]` with keyword arguments** (`m[1, k: 2]`) goes through `mrbbc_call_kw` like `call` and `.()`; `Method#call`,
  `to_proc.call` and `UnboundMethod#bind(o).call` / `bind_call` with keywords already reached the program's `mrbbc_user_call_kw`
  (`method_call_kw`). `Method#curry` is not covered.
- **A bare `format` / `sprintf`** with no definition in the program is Kernel's: ArgumentError "too few arguments" (it was a
  NoMethodError; `format_bare`).
- **`scripts/mrbbc-gem-sources.rb`**: files a gem loads through a `Dir[...]` glob require are in `$LOADED_FEATURES`, so the tool
  lists them whenever the entry triggers them; the missing `validations/*.rb` of the 678-file list came from a boot that never
  loaded `ActiveModel::Validations` (no `ActiveRecord::Base`), not from the tool (ActiveRecord is not installed in this
  container: checked with a fake gem that globs its parts in `tests/bc2cpp/mrbbc_gem_sources.rb`). The list keeps CRuby's finish
  order exactly, and `--report` warns about an order hazard: a file listed before a file it `require_relative`s at its top level
  (a circular require).

## ActiveRecord as a closed program: the boot

The second Rails slice is `require 'active_record'` run in `nfcast-rb` by `discover --interp`, as ActiveSupport's was. The
entry is a walked one (the plain `eager_load!` calls leave `ActiveRecord::Base`, `Persistence`, `ConnectionPool` ... as
unresolved autoloads, so the list would miss the files that define most of the names the program calls):

## ActiveRecord as a closed program

ActiveRecord 8.1.4.1 with ActiveSupport and its dependencies, compiled as one closed program (`scripts/mrbbc-gem-sources.rb`
for the source list, `bc2cpp` for the bytecode, `mrbbc_lower --report-all` for the refusals). The sections below say what each
group of refusals was and how it was fixed.

### The source list must include the autoloaded files (the "program-defined name is refused" refusals)

`SENDB of method 'with_connection' with a block is not lowered yet` (x24), `define_cached_method`, `defined_for?`, `save`,
`configs_for`, `touch_attributes_with_time` ... are names the gems DO define, and the lowering is right to refuse them: the
program did not contain the files that define them. `scripts/mrbbc-gem-sources.rb` records `$LOADED_FEATURES` after running the
entry under CRuby, and a boot of `require 'active_record'; ActiveSupport.eager_load!; ActiveRecord.eager_load!` does not load
`active_record/base.rb` (so no `connection_handling.rb`, no `connection_pool.rb`) nor `active_support/code_generator.rb`
(`autoload :CodeGenerator` is not an eager autoload). The report's refusals of those names went from 70 to 0 with a boot that
touches every pending autoload:

```ruby
require 'active_record'
ActiveSupport.eager_load!
ActiveRecord.eager_load!
walk = lambda do |mod, depth, seen|
  return if depth > 4 || seen[mod]
  seen[mod] = true
  mod.constants.each do |n|
    v = begin
      mod.const_get(n)
    rescue Exception
      next
    end
    walk.call(v, depth + 1, seen) if Module === v && v.name.to_s.start_with?('ActiveRecord')
  end
end
walk.call(ActiveRecord, 0, {})
def run; puts ActiveRecord::VERSION::STRING; end
run
```

`ruby scripts/mrbbc-gem-sources.rb ENTRY --gem-home DIR` (run with plain `ruby`, not `bundle exec`: the subprocess would
inherit bundler's `RUBYOPT` and fail to find the gems) gives 846 files (863 loaded, 19 left out); run with
`RT_CFLAGS=-DMRBBC_SOURCE_POSITIONS=1 MRBBC_LOWER_LENIENT=1 ... discover --interp LIST -o units.json`.

- **Discovery aids:** `MRBBC_LOWER_LENIENT` now also covers the generic "a class << body with SETCONST/..." refusal (it stopped
  the build before the lenient pass could run); an IR slot error (`unknown slot vargs2`) from `mrbbc_vargs_make` emitted in a
  body that took no vargs request is gone (the array is in the destination already).
- **A pattern behind most gaps:** when the program defines a method of a core name (`instance_method`, `lineno`, `union`,
  `concat`, `name`, `include` ...) on some class, the call sites of that name become dispatch sites, and the builtin of the
  name must still answer for every receiver without a program method. The lowering had many builtin forms guarded by
  `!dispatch`. Run-time gaps fixed, in the order the boot hit them (each has a CRuby-`.want` test in `tests/mrbbc/lower`):
  1. `Object.instance_method(:x)` when some `klass.define_singleton_method :instance_method` exists (delegate.rb)
     (`dsm_core_name`).
  2. `include` in a class body when the program defines `include` (`Concurrent::ReInclude`): the self call raised NoMethodError
     "for Object"; it now looks self up and falls to the builtin, and `super(*modules)` of a program's `include` / `extend`
     reaches the builtin (`include_defined_core`).
  3. `Regexp.union` / `escape` with a program `union` (`regexp_union_defined`).
  4. The `core_extra` builtins (`lineno`, `label`, `cause`, `const_set` ...) where the program defines the name
     (`caller_lineno_defined`).
  5. The value builtins `concat`, `sort_by`, `delete`, `divmod`, `merge`, `between?`, `times`, `find_index`, `rindex`,
     `each_line`, `finite?` ... and the `core_more` table with a program method of the name (`builtin_name_defined`).
  6. A self call of `name` (also `constants`, `superclass`, `instance_variables`) in a module method when the program defines
     `name` for other classes: the finder raised instead of falling to Module#name (`self_name_defined`).
- **Where the boot stands:** round 2 of `discover --interp` (8 units; round 1 stops at I18n's `load_path`, as ActiveSupport's did) stops in
  delegate.rb; the boot is NOT complete. The next gap: **`class Delegator < BasicObject`** (delegate.rb:41): GETCONST `BasicObject` is
  "the core constant BasicObject is not lowered yet", and every subclass of BasicObject (a proxy with `method_missing`) is
  affected. Rough size: medium to large. The class value exists (`ancestors` shows it) but a program class cannot take it as
  a superclass, and instances of such a class must not answer Object's builtins (`class`, `is_a?`, `inspect`, `==` ...:
  the by-name builtin tables answer for every receiver) so `method_missing` gets them; delegate.rb also does
  `::Kernel.dup` with `class_eval { alias __raise__ raise; undef_method ... }` and `include kernel`.
- **The class_eval family, and the gaps after it** (each has a CRuby-`.want` test in `tests/mrbbc/lower`; the boot ran with
  `class Delegator < Object` and `::Kernel.dup` patched out of a SCRATCH copy of delegate.rb, the refusals below being the
  other groups'; the gems dir was not touched):
  1. `base.class_eval do ... end` (lazy_load_hooks.rb:45): `active_support/code_generator.rb` defines `class_eval`, so every
     block-form `class_eval`, `module_eval`, `class_exec`, `module_exec` and `instance_exec` site is a dispatch site and the
     lowering's builtin forms (`!dispatch`) were skipped. The static forms (a literal block of a known class) keep
     `!dispatch`; with a program method of the name the call is the dynamic one: the lookup first, and in the branch that found
     nothing the builtin (`mrbbc_eval_blk_val`, `mrbbc_instance_exec`, `mrbbc_eval_string`; `eval_blk_dyn`, `inst_exec_dyn`
     in the chain of `lower_send`). A self call (`class_eval <<-RUBY, __FILE__, __LINE__ + 1` in a class body,
     broadcast_logger.rb:127) is lowered as the self-mode explicit call (`class_eval_defined`).
  2. `ruby2_keywords def ...` in a class body or `class << self` (delegate.rb): nil (`ruby2_keywords_body`).
  3. `self.public_instance_methods` / `instance_methods(false)` of a class body where the program defines the name for other
     classes (`klass.define_singleton_method :public_instance_methods do |all = true| super(all) | ... end`): the self call
     looks self up, then the builtin; `super(all)` of that method, in a `define_method` body too (`mrbbc_dm_super`'s miss now
     calls `mrbbc_super_builtin`, which runs `instance_methods` and kin), reaches the builtin (`instance_methods_dsm`).
  4. `RbConfig::CONFIG["libdir"]` (deprecation/reporting.rb:154): `rbconfig.rb` is the host's and in no source list, so the
     prelude (`tests/mrbbc/runtime/closed_world_prelude.rb`) defines a Linux `RbConfig::CONFIG`.
  5. `Encoding::GB18030` (inflector/transliterate.rb:8) and the other named encodings: Encoding objects with a name only (no
     String is ever in them), plus `Encoding::ASCII` (`encoding_named_consts`).
  6. `ObjectSpace::WeakMap` (descendants_tracker.rb:20, `RUBY_ENGINE == "ruby"`): the prelude defines it as an identity Hash
     (strong keys; a closed program's objects live as long as it does), with the methods `WeakSet` and the Truffle branch use.
     Also: `weakref.rb` is dropped from the scratch list (the runtime's `WeakRef` builtin makes "reopening a core class WeakRef"
     a NotImplementedError): the list builder should leave it out.
  7. `prepend M` in `class Class` (class/subclasses.rb:23) where the program defines `prepend` (collection_proxy.rb, callbacks.rb):
     the self call looks self up, then `mrbbc_prepend` (`prepend_defined`; explicit `K.prepend(M)` already did).
  8. `Enumerable::SoleItemExpectedError = remove_const(:SoleItemExpectedError)` (core_ext/enumerable.rb:25): a class defined in
     a module is found by its full name, not in the module's constant list, so `remove_const` raised NameError; it now gives
     the class (`core_module_const_move`). The name stays readable through the module (CRuby's removal would not leave it).
- **Where the boot stops now:** round 3 of `discover --interp` (35 units) stops at core_ext/enumerable.rb:26,
  `singleton_class.prepend(ActiveSupport::EnumerableCoreExt::Constants)` inside `module Enumerable`: `undefined method 'unshift'
  for Class` (the explicit `prepend` of a singleton class value goes to the Array#prepend / `mrbbc_send_prepend` path, which
  does not take a singleton class receiver). Small. Not fixed: `class Delegator < BasicObject` and `::Kernel.dup` +
  `class_eval { alias __raise__ raise; undef_method ... }` (a Module#dup of Kernel; the BasicObject group), and
  `::Kernel.instance_method(:respond_to?)` (delegate.rb:110, an UnboundMethod of a builtin: NotImplementedError today).
  Another thing met while writing tests: with names stripped (the default `--no-sym-names`), a def's name that no symbol
  literal of the program spells prints as `<sym>` in `instance_methods` (use `include?(:literal)` in a test).
- **Lowering refusals met:** none blocked the boot after the lenient change (the first failure was the SETCONST-in-`class <<`
  one above, which is another agent's lowering gap); the refusals stay run-time NotImplementedErrors.
- **Subclassing core String, and the eight gaps after it** (each has a test in `tests/mrbbc/lower`; `tests/bc2cpp/mrbbc_string_subclass.rb`
  compares the forms with CRuby in the three layouts with stress GC). The boot stopped at `class SqlLiteral < String`
  (arel/nodes/sql_literal.rb:5):
  0. **A program's subclass of String** (`string_subclass.rb`, `string_subclass_ivars.rb`, `string_subclass_sql.rb`): an instance is
     a String whose `MStr.sub` byte (in the padding after `enc`: no size and no cost for a plain String) is 1; it keeps its bytes
     in a buffer of its own and, where the inline buffer would be, its class and the holder of its instance variables (an Object,
     made at the first `@x =`; `StrSub`). Every builtin that reads a String reads it, so the only places that look at the byte are
     the class of the value (`class_of_value`, `class_name`, `is_a?`), the lookup of the program's methods (`core_override`,
     `user_method`, `mrbbc_find_op`, `mrbbc_binop`, `getidx`), `new` / `initialize`, `dup` / `clone` (the class and the ivars),
     `to_s` (a copy: Ruby 3's) and the collector. A String method that makes a String gives a plain one (Ruby 3's). `super` into
     String's builtin (`str_super`) runs the builtin on a plain copy of the bytes (so that it does not find the subclass's own
     method) by name: `initialize`, `<<`, `concat`, `[]`, the operators and the one- and no-argument builtins of the runtime's by-name
     tables; a changing one (`!`, `replace`, `insert`, `prepend`, `[]=`) copies the result back. Not done: `ancestors` of a String
     subclass (NotImplementedError: the builtin ancestors are not listed), `super` with two or more arguments other than `[]` and
     `concat`, keywords to a String builtin, and the reference-counting build (`MRBBC_RC`) does not count the holder.
  1. **`Module#constants`** gave Object's constants to every class (the eval units' `MRBBC_EVAL_UNITS` Hash reached
     `Psych::ClassLoader`'s `constants.each`, whose `konst.inspect` of it died in `inspect_value`) and left out the included modules'
     (`constants_inherit.rb`). Not done: a class or module nested in the receiver is not in the list (it is found by its full name).
  2. **psych.so's classes** in the prelude (`Psych::Parser` with the encoding constants, `Handler`, `Emitter < Handler`, `ClassLoader#path2class`,
     the visitors' bases, `LIBYAML_VERSION`): `nodes/stream.rb:13` read `Psych::Parser::ANY`. Enough for `require 'yaml'` to load;
     `parse` and `Emitter.new` raise NotImplementedError (the extension is still the layer route described below).
  3. **A keyword default that names an earlier keyword** (`def class_attribute(*attrs, instance_accessor: true, instance_reader:
     instance_accessor)`): `mrbc_rb` made it a call of `instance_accessor` on self (the fork's parser declares the keywords after the
     whole list, which the pinned-mruby tests keep: `err/kw_default_kw.rb`); with `--mruby41` (the closed world's route, CRuby's
     language) it is the local (the Discourse batch's `page/limits.rb` has the same shape; not rerun).
  4. **`send` in a program that defines `send`** (concurrent-ruby's `Agent#send`): every `x.send(:private, name)` was a
     NoMethodError for a Class. The site asks the receiver's lookup first and runs the builtin family for a receiver that has no
     `send` (`send_builtin_with_program_send.rb`). Also: `private`, `public` and `protected` of a String name, and `respond_to?` of a
     class no longer answers a private singleton method and answers a method of an extended module (`singleton_private_respond_to.rb`).
  5. **A trailing `require`** (active_record/errors.rb ends with `require "active_record/associations/errors"`, which reopens
     `ConfigurationError`): the source list has a required file before its requirer, so `associations/errors.rb` ran before
     `errors.rb`. `scripts/mrbbc-gem-sources.rb` now moves such a file (the last statements of its requirer are literal requires, and it
     is the file listed right before it) to after the requirer (`hoist_tail_requires`; `uri.rb`'s and `tzinfo.rb`'s requires too, which
     only reopen their modules); `tests/bc2cpp/mrbbc_gem_sources.rb` checks it. The list of the boot must be written again with it.
  6. **`Module#append_features`**: ActiveSupport::Concern's `append_features` (`extend Concern`) was never called, so
     `ClassMethods` was not extended and the `included` block did not run (`undefined method 'action'` at
     `NoDatabaseError`'s `action "Create database"`). `include` now calls a program's `append_features(base)` in place of the
     inclusion, then `included`, per module as CRuby does; its `super` is the inclusion (`module_append_features.rb`).
  7. **`module_eval(String)` on a singleton class** (`class << self; delegate :x, to: :y; end`, scoping.rb:78): the unit of the
     class's `instance_eval` (a singleton class value is its owner's).
  8. **Instance variables of a Hash or Array subclass instance** (`ActiveSupport::InheritableOptions < OrderedOptions < Hash`, `@parent`;
     active_record.rb:534): the same holder as the String's, after the record (`MULTI_SUBCLASS` in the Hash's header, as the Array's);
     `dup` and `merge` copy them, and `super() { |h, k| ... }` of a Hash subclass's `initialize` sets the default proc
     (`mrbbc_super_builtin_blk`; `hash_subclass_ivars.rb`).
- **Where the boot stops now:** round 6 of `discover --interp` (65 units) stops at activesupport/backtrace_cleaner.rb:90,
  `Thread.method(:each_caller_location).arity`: `undefined method 'each_caller_location' for class '#<Class:Thread>'` (a NameError:
  the runtime's Thread has no `each_caller_location`, and a program cannot reopen it, as `class Thread` would replace the runtime's
  own). Small: a builtin singleton method of Thread that answers `arity` (the file has both the 3.3 and the 3.4 form). Met on the way
  and not fixed: with names stripped, `instance_variables` lists only the instance variables whose name some symbol literal of the
  program spells (`:@x`), an object of a plain class included (a write-only `@x` lists nothing); `itself` and `Module#include?` of a
  singleton class value are not lowered.
- **Native extensions the list drops, and what the boot needs of each.** The boot run under CRuby (boot_ar4.rb, gems of the
  list) loads these `.so` files; `ruby scripts/mrbbc-gem-sources.rb ENTRY --gem-home DIR --report --cx-exts FILE` names the
  ones a closed program gets from the CRuby layer (`scripts/mrbbc-cx-ext.rb`: the real C extension, unmodified, through
  `tests/mrbbc/runtime/cruby_compat`, built by `mrbbc-cx-ext.rb --build date,bigdecimal,digest,etc,zlib,strscan PROGRAM -o OUT`).
  The load-time uses were found with a `TracePoint` over the boot (calls on the extension's constants made from outside it) and
  `$LOADED_FEATURES` hooks (who requires each `.so`).

| Extension | What the AR boot does with it at load time | Status |
| --- | --- | --- |
| `date_core.so` | `require 'date'` (time.rb); AS reopens `Date`/`DateTime` in class bodies: `alias_method` of `to_s`, `<=>`, `inspect`, `include DateAndTime::...`, 40 method definitions (`core_ext/date/*`, `date_time/*`); `class DateTimeWithOffset < DateTime` (tzinfo) | **works**: date 3.6.0's `date_core.c`, unmodified, with the gem's own `date.rb` compiled in; test `cruby_compat/test/date_rb` (`Date.new`, `strftime`, `iso8601`, `parse`, `strptime`, arithmetic, `DateTime`, `sort`, `min`, ranges) matches CRuby. Linked by `mrbbc-cx-ext.rb --build date`: about +316 KB of text, +10 s of build |
| `bigdecimal.so` | `require 'bigdecimal'` and `bigdecimal/util` (json.rb:5, big_decimal/conversions.rb:4); `class BigDecimal` body of AS `core_ext/object/json.rb:124` and `numeric.rb:5` (`BigDecimal.include ...`); bigdecimal.rb's `class Integer < Numeric`, `Float`, `Rational`, `Complex` (util.rb) | **works**: bigdecimal 4.1.4 (the boot's gem version), its `bigdecimal.rb` and `util.rb` compiled in; test `bigdecimal_rb` (`BigDecimal()`, arithmetic, `round` modes, `to_s('F')`, `to_d`, `sqrt`, `**`) matches CRuby. `BigMath.log` and `exp` call `Math.lgamma`, which the runtime lacks (not done; they also needed endless `bsearch`, added). +324 KB text |
| `digest.so`, `digest/md5`, `sha1`, `sha2`, `rmd160` | `require 'digest'` (rubygems: loaded before the boot's own code); `Digest::UUID` module body (`core_ext/digest/uuid.rb`) names `Digest`; no hash is computed at load | **works**: digest 3.2.1 (digest.c and its own MD5, SHA1, SHA2, RMD160 code, no OpenSSL), the gem's `digest.rb` and `sha2.rb` compiled in, `Digest::MD5` etc. by `const_missing` -> `require 'digest/md5'` -> `Init_md5`; test `digest` matches CRuby's own digest (hexdigest, base64digest, incremental update, `dup`, `SHA2`). +90 KB |
| `zlib.so` | `require 'zlib'` (active_record.rb:33); no call at load | **works**: zlib 3.2.1 against the system libz; test `zlib` (`crc32`, `adler32`, `Deflate`, `Inflate`, `gzip`, `gunzip`, streaming) matches CRuby. GzipReader/Writer on IO objects and encoding options raise NotImplementedError (the layer has no real IO value or transcoder). +68 KB and `-lz` |
| `etc.so` | `Etc.nprocessors` (concurrent-ruby's `processor_counter.rb:1`, called at load for `Concurrent.processor_count`), `Etc.systmpdir` (tmpdir.rb:14) | **works**: etc 1.4.6; test `etc` matches CRuby (`nprocessors`, `systmpdir`, `uname`, `getpwuid`, `getgrgid`, `sysconf`, `confstr`). The `IO#pathconf` it defines on `rb_cIO` is skipped (no IO class value). ~0 KB |
| `strscan.so` | `require 'strscan'` (tzinfo's `posix_time_zone_parser.rb:4`); no use at load | **works** (layer test `strscan`): `mrbbc-cx-ext.rb --build strscan`; the AR boot needs it only for POSIX TZ strings |
| `pathname.so`, `stringio.so`, `monitor.so`, json `parser.so` and `generator.so`, `enumerator.so`, `fiber.so`, `rational.so`, `complex.so`, `enc/*` | `Pathname` in json.rb:8, `StringIO` (psych), `Monitor`; JSON in `decoding.rb:5` | runtime builtins (`Pathname`, `StringIO`, `Monitor`, mruby-json, core): nothing to link |
| `cgi/escape.so`, `erb/escape.so` | `ERB::Util.html_escape` and `CGI.escapeHTML` are defined at load by `erb/util.rb` and `cgi/util.rb`, which keep a Ruby fallback when the extension is missing | not needed (the layer tests `cgi_escape` and `erb_escape` run the C ones: they could replace the fallback for speed) |
| `psych.so` (+ libyaml) | `require 'yaml'` (active_record.rb:32) loads 35 files of psych's Ruby part, which require `psych.so` first and then name its classes (`Psych::Parser`, `Psych::Emitter`, `Psych::Handler`, `Psych::LIBYAML_VERSION`); calls at load: `Psych.add_builtin_type` (`ordered_hash.rb:5`), `Psych.load_tags` and `dump_tags` (`time_with_zone.rb:612`, `active_record.rb:633-636`), `Psych.respond_to?` (`coders/yaml_column.rb:8`); no document is parsed or dumped at load | **stubbed in the prelude (the load only)**; the plan was: the C-defined classes `Psych::Parser` (with `Mark`, the encoding constants), `Psych::Emitter < Psych::Handler`, `Psych::Visitors::ToRuby/YAMLTree` bases and `LIBYAML_VERSION`, in a prelude, with `parse`/`start_stream` raising `NotImplementedError`: enough for the load. A production Discourse needs real YAML (site settings, locale files at boot: `YAML.load_file`, fixtures); the layer route is open (psych 5's `ext/psych`, five C files, against the system libyaml: `/usr/include/yaml.h` is present here), not tried |
| `openssl.so` | `require 'openssl'` (active_support/digest.rb:3) loads openssl's 12 Ruby files (`openssl/ssl.rb` requires `io/nonblock`, `socket`); the only load-time constant read is `OpenSSL::Cipher::CipherError` (`message_encryptor.rb:116`, a class-body constant); `OpenSSL::Digest::SHA256` etc. are read inside methods (`schema_statements.rb:1650`: index-name hashing, `key_generator.rb`, `digest/uuid.rb`) | **not done, classified**. Stub: `OpenSSL::OpenSSLError`, `OpenSSL::Cipher::CipherError`, `OpenSSL::Cipher.new` raising NotImplementedError. The digest and HMAC part (`OpenSSL::Digest::MD5/SHA1/SHA256`, `OpenSSL::HMAC`, `OpenSSL::PKCS5.pbkdf2_hmac`, `fixed_length_secure_compare`) is a thin Ruby layer over the working `digest` extension (about 80 lines), which covers AR's index names, `KeyGenerator` and `MessageVerifier`; `OpenSSL::Cipher` (AES-256-GCM: `MessageEncryptor`, `ActiveRecord::Encryption`, `cookies.encrypted`) and TLS need libcrypto (the real `openssl.so` through the layer is a large job) |
| `socket.so`, `io/nonblock.so` | `require 'socket'` (ipaddr.rb:19, which AS's `object/json.rb:6` requires): ipaddr's class body reads `Socket::AF_INET`, `AF_INET6` constants | not done: stub the two constants; `Socket.gethostname` (logging) one function; `IO#nonblock=` is only called by openssl/ssl.rb at run time |

Nothing else of the 846 files that name these constants calls them at load time; the boot has not yet run to the end (it stops at the
class_eval family and `BasicObject`, above), so a call this trace missed may still appear then.

# force every pending autoload: a closed program has no autoload, its files must all be in the list
seen = {}
walk = lambda do |mod|
  next if seen[mod.object_id]
  seen[mod.object_id] = true
  mod.constants(false).each do |c|
    (mod.const_get(c) rescue next) if mod.autoload?(c)
    v = (mod.const_get(c) rescue nil)
    walk.call(v) if Module === v && Module.instance_method(:name).bind_call(v).to_s.start_with?('Active', 'Concurrent', 'I18n', 'TZInfo')
  end
end
%w[ActiveSupport ActiveModel ActiveRecord ActiveRecord::Base].each { |n| walk.call(Object.const_get(n)) }
```

(910 files instead of 678.) The report then has MORE functions (17,222) and different refusals (141 after the fixes below).
`require 'pp'` in the boot is also wanted: `pretty_print` methods call `q.object_group` (PP is not in the program otherwise;
those calls are run-time looked-up now, NoMethodError, see below).

### Call and block forms

- `raise Klass, msg, backtrace` (and `raise(*args)`): `mrbbc_raise_bt` checks the third argument as CRuby does (nil, a String or an
  Array of Strings; else TypeError) and drops it, the runtime keeps no backtraces; `mrbbc_raise_splat` takes the Array's elements.
- A call of a name that only a `define_method` of a name known at run time can answer (`before_save :x, if: ... { ... }`):
  `dyn_dm_call` took only plain calls; it takes any shape now (block, keywords, splat), looked up on the receiver at run time
  as a defined name's call is (`dyn_dm_block_kw.rb`). This also lowers the calls of names a missing source would have defined
  (`object_group`, `seplist`, `tag!`): they raise NoMethodError when they run, not a build refusal.
- `UnboundMethod#bind_call(obj, *args, k: v, &blk)`: block, splat and keywords (`method.bind_call(self, ...)`). A Method's call with
  keywords goes through the program's keyword dispatcher `mrbbc_user_call_kw` (a weak symbol of the runtime: the lowering generates
  it for a program that needs it, `sh.user_call_kw`).
- `to_enum(:m, a, k: v)` and `enum_for` (with a size block too): the keyword Hash is the Enumerator's last argument, marked, and the
  Enumerator's each calls the method with keywords (`mrbbc_to_enum_kw`, `to_enum_keywords.rb`).
- `select!(*args, &block)`, `keep_if`, `filter!`: the splat Array must be empty. `Array#bsearch_index { }`.
- `IO.popen` and `IO.pipe` (block or not, any arguments): the runtime has no child process pipes, so the call raises
  NotImplementedError when it runs (`mrbbc_host_const_send`); `processor_counter.rb` only calls them lazily.
- `undef_method(*names)`, `remove_method(*names)`, `private_class_method(*names)`: a splat's elements are the names.
- A self call `format` with no argument is the program's method (a Kernel `format` needs an argument), also when the program
  defines `format` on another class; a self call of `sort_by`, `each_with_index`, `max_by`, `min_by`, `partition` with a block
  (ActiveSupport's `Enumerable#in_order_of`).

### Not done

- `retry` in a rescue clause of a `begin/rescue/ensure` (`mrb_b2063`, ActiveRecord's `with_raw_connection`): "a jump out of an
  ensure-protected body". The ensure-with-one-rescue lowering (two regions, `rescue_ensure_shape`) has no jump from the rescue
  region back to the start of the body; nested mode needs two or more ensures. Reproduced by `begin; yield; rescue E => e;
  retry if n < 3; raise; ensure; x; end`.

### ActiveRecord as a closed program: BasicObject

`delegate.rb` (a Ruby default gem, `Delegator`, `SimpleDelegator`) is in the closed-world list, and the boot stopped at its
`class Delegator < BasicObject` ("the core constant BasicObject is not lowered yet"). The same idiom is
`ActiveSupport::ProxyObject`, the ancestors of `CollectionProxy`, and the BasicObject-based DSLs. What a closed program now does
(`tests/mrbbc/lower/basicobject_proxy`, `basicobject_proxy2`, `basicobject_selfcall`, `self_instance_methods_defined`;
`tests/bc2cpp/mrbbc_delegate.rb` for delegate.rb itself, compared with CRuby):

- **`BasicObject`** is a constant (`core_class`). An instance of a class whose superclass chain ends at BasicObject without
  passing Object (`basic_rooted`) answers BasicObject's own methods only (`basic_object_name`). Every other name is
  `method_missing`'s, or NoMethodError without one: a direct call (`mrbbc_mm_wanted`), a self call and a `send`/`public_send`
  (`mrbbc_mm_wanted_self`), a binary operator (`obj_op`), `[]` and `[]=`. The lowering notes that a class has BasicObject as its
  superclass (`Shared::basic_object`) and only then guards the names of Object and Kernel (and does not lower a self call of
  `class`, `size` ... as the reflection fast path), so a program without a BasicObject class costs nothing.
- `ancestors`, `superclass` and `instance_methods` end at BasicObject (`BasicObject.instance_methods` is the CRuby list).
- **`::Kernel.raise(...)`, `Kernel.format` ...**: a send of a Kernel module function whose receiver is the constant Kernel is
  decoded as the self call of the same name (`decode_lowered`), so `::Kernel.raise` in a BasicObject class works.
- **`::Kernel.dup`** (delegate.rb's `kernel = ::Kernel.dup; kernel.class_eval { alias __raise__ raise; undef_method ... };
  include kernel`) makes an anonymous module (`MClassX::kcopy`) of Kernel's builtin methods. Including it gives the instances the
  public Kernel and Object methods (`class`, `is_a?`, `respond_to?`, `send`, `instance_of?` ...) except the ones delegate.rb
  undefines (`to_s inspect !~ === <=> hash`, a fixed list in `kcopy_answers`) and Kernel's private functions, which are
  `method_missing`'s (forwarded to the target). `undef_method` of a builtin name on it records nothing, `alias __raise__ raise`
  is the alias of a builtin, and `ALIAS` and `UNDEF` are allowed in a class_eval block of a class (`class_blocks`).
- **Smaller pieces delegate.rb needed**: `ruby2_keywords` in a class body (a no-op, `mrbbc_ruby2_keywords`);
  `::Kernel.instance_method(:respond_to?)` (an UnboundMethod of the builtin, by its alias number);
  `self.public_instance_methods` / `instance_methods` / `private_instance_methods` in a class body of a program that defines a
  method of that name for other classes (`define_singleton_method :public_instance_methods` in DelegateClass); `__id__` is
  `object_id`.
- **Not done**: `DelegateClass(Array)` (it needs `Array.public_instance_methods`, a core class's method list, and
  `Proc#ruby2_keywords`); `Delegator#initialize_clone`'s `clone(freeze: ...)` (a builtin with keywords is refused, the delegate.rb
  test builds with `MRBBC_LOWER_LENIENT=1`, which makes the refusal a run-time one); constants inside a BasicObject class are
  looked up in Object too (CRuby needs `::Object::X`: a closed program that runs under CRuby never relies on the difference);
  `NoMethodError#name`, `Kernel.method_defined?`/`private_method_defined?` of the builtin names; `instance_methods(false)` of a
  class made of endless defs lists a wrong name (`:"<sym>"`, found while testing, on a plain class too: not fixed here); a
  BasicObject class's dynamic `send(:[]=, ...)` (a computed name) is refused as before.

### ActiveRecord as a closed program: the boot, the gaps after the String subclass

The boot (`discover --interp` on the 889-file list, lenient, with the json, BigDecimal and Date C extensions stood in by a scratch
Ruby file: the real ones link through the CRuby layer, which the interpreter cannot run) went on from `backtrace_cleaner.rb:90`
through these gaps, each with a lower test (CRuby's `.want`) or a differential test:

- `Thread.each_caller_location` (the prelude: BacktraceCleaner picks its implementation by the method's arity).
- pack/unpack `@` (the cache coder's templates `"@#{n}C"`), `class Numeric; def ...` reaching Integer and Float
  (`1.kilobyte`: the reopening list lacked Numeric, so the program got a second Numeric class).
- `socket.rb` and `timeout.rb` are left out of the source list (`scripts/mrbbc-gem-sources.rb` EXCLUDES): the prelude has the Socket
  constants ipaddr reads, and a `Timeout` that runs the block without a limit (the gem needs a watcher thread).
  `weakref.rb` too (the runtime has WeakRef).
- StringIO in the prelude, in Ruby (the runtime has none; `ActiveSupport::Gzip::Stream < StringIO` needs it at load), with a
  differential test (`tests/bc2cpp/mrbbc_stringio.rb`); `ConditionVariable` (one thread: wait returns at once).
- `respond_to?` of a Method or an UnboundMethod (uri's `TO_S.respond_to?(:bind_call)`); block-form Hash#each_pair, partition,
  max_by, min_by, sum, grep and grep_v when the program defines the name on its own classes (`pattern.each_pair`).
- `%r[a\[b]` keeps the backslash of an escaped delimiter that is a regexp metacharacter, and `defined?(Const.call)` of an undefined
  constant is nil, both under `--mruby41` only (the golden data is mrbc's, which drops the backslash and raises).
- `String#tr` with a non-ASCII set (`tr(".+-", "\u01C0\u01C1\u01C2")`, a code point path next to the ASCII one).
- `Process.method(:clock_gettime)` (timeout.rb keeps it); `Module#<` of a singleton class value against a module its owner extends
  (concurrent-ruby's `safe_initialization?`).
- **`MRBBC_MISSING_FEATURES`.** A closed program's `require` is a no-op, so a gem's optional `require 'native_ext'` succeeded where
  CRuby's raised LoadError (concurrent-ruby's `concurrent_ruby_ext` made `AtomicReferenceImplementation` an empty
  `CAtomicReference`). The source-list tool records the features that raised LoadError and were not loaded afterwards (a
  CRuby-version segment is a `*`) and writes them as `MRBBC_MISSING_FEATURES` (`SOURCES.missing_features.rb`, listed after the
  prelude); `require` raises LoadError for them (the prelude has LoadError). Test `tests/bc2cpp/mrbbc_missing_features.rb`.
- `super` in the `new` of a module a class extends (`SafeInitialization`) reaches Class#new (`class_new_dyn`: allocate, find and
  run initialize), `singleton_class.send :alias_method, :private_new, :new` (and the `send` family naming `alias_method` on a
  singleton class) is an alias site, and `private_class_method :new` is accepted (a `new` with a receiver is not refused).

Not done: the real json parser and generator, BigDecimal and Date are not run by the interpreter (the stand-ins above); the boot
still stops further on (see the boot log's last round).

### The Discourse boot: load order, core methods, and how far it goes

Measured on a build of the first 1000 parts of the source list (plus the units of the recorded eval strings); the whole world has not
been rebuilt since.

- **Load order.** A file that requires another one after its own code (a class body that ends in requires, an autoload in the middle)
  ran whole before or after it, and constants were missing. `--split-requires` lists the parts of such a file around the files it
  starts, by the load sites that discovery records (`load_site` in `tools/world/discover.rb`). A class or module that is cut is opened again on its own lines. A file is not cut where a
  local variable is used on both sides, or after a bare `private` in the body. Not split: a file that is started
  from the middle of a method or an expression.
- **Core methods.** `super` from a subclass of a core class, an alias of a builtin, `Module.instance_method(:name).bind_call` and
  `send(:[], ...)` find the prelude's `__super__` method of the name. The prelude must lower without the lenient switches.
- **Strings.** `Kernel#eval` of a String runs only for a recorded unit: a string that does not depend on the call's binding. A
  `class_eval` string that defines classes or constants is a unit that opens the class again. Of the recorded strings, 5 have no unit
  for what they contain, and 173 come from a file outside the world; those raise NotImplementedError.
- **`caller` in a program that defines a `caller` method** (erb's compiler.rb measures the depth with it in a class body).
- **`module Template::Handlers` in `module ActionView`** is the scope `ActionView::Template::Handlers`; the lowering dropped `Template`.

- **Definition hooks.** `inherited` (a class statement and `Class.new`, before the body), `method_added`, `singleton_method_added` and
  `prepended` run when the program defines them, and `prepend` calls the module's own `prepend_features`. `const_added` is not run
  (only zeitwerk defines it).
- **Pathname** is `closed_world_pathname.rb`, listed after the prelude: CRuby 4.0 has the class built in, so no source file has its
  methods. `closed_world_bundler.rb` has Bundler's classes only: `lib/plugin_gem.rb` names them when it loads, and a call that
  would resolve or install a bundle is a NoMethodError.
- **`respond_to?` and `Module#instance_method` of core methods** answer from tables generated from CRuby 4.0
  (`scripts/mrbbc-respond-names.rb`): ActiveSupport's `delegate ..., as: Integer` writes its methods from the parameter lists.
- **`module Enumerable`** of the program is included in Array, Hash, Range, Struct, Set and Enumerator; their builtins come first.
- **ERB.** `ERB#result` of a template without tags is a unit (it reads nothing of the binding), so `discourse_defaults.conf` renders.
- **Subclasses of Module.** Six classes of the world inherit from Module (`AcceptsMultiparameterTime`, `GeneratedAttributeMethods`,
  ...). `new` of one makes a module that keeps its class (`MClassX.modcls`), where the method lookup after its own singleton methods
  starts. `inspect`, `hash` and `to_s` that such a class defines are not used by the runtime's own printing and hashing.
- **Finalizers** run at the end of the program only, never at a collection.
- **Names that Kernel, a core class and the program share.** ActiveSupport puts `class_eval` on Kernel, `bytes` on Numeric, and many
  classes (or the OpenSSL extension) have a `rand`. A class value takes Module's builtin before a method of Object or Kernel; a number
  takes the program's Numeric method when Integer or Float has none of the name; a self call of a Kernel function (`kernel_fallback_name`)
  asks for self's own method, then runs the builtin.
- **`super` in a class's own ancestors.** A method of a module that a class or an object extends continues with the next extended module
  (`initialize_generated_modules` of Active Record), and with a superclass's (`singleton_super`).
- **`delegate` of a computed list** (`AssociationReflection.public_instance_methods - public_instance_methods`) builds one string of
  methods in an order that CRuby's method table gives. Each `def ... end` of such a string is a unit of its own
  (`ConstantScope.method_parts`), so the order need not match; a string with one unknown method defines none of them.
- **Extensions beside the program.** The names of a linked extension's methods (`token`, `format`) are looked up at run time in every
  call, so they must not be treated as names the program never defines: `Kernel#format` is the fallback of such a call.
- **Struct factories.** `mark_struct_factories` finds the constants that name a class written `class X < Struct`, by lexical scope and
  full name; their `new` is lowered as `Struct.new`, and `mrbbc_struct_new` checks the receiver when it runs. A class that is also
  assigned, is a module elsewhere, or defines `new` is left out.
- **Strings that read the caller's locals.** `class_eval <<~RUBY` sees the locals of the method that calls it, and a unit does not. In the
  recorded boot only Faraday's `Options.memoized` does it, and `mrbbc-eval-units.rb` rewrites that one idiom.
- **Finding the next stop.** A build of the prelude, the standard library's parts and one gem's parts takes about two minutes, against ten
  for the 2400-part sample, and several gems can be tried at once.
- **Plugins.** `Plugin::Instance#activate!` evaluates `plugin.rb` as a string, and that string requires the plugin's files in the middle of
  its own classes. `--defer-evaluated` lists such files as `FILE#D`: each becomes a lambda in `MRBBC_DEFERRED_FILES` that the `require` runs
  once. `plugin.rb` itself is an eval unit of kind `instance`; a class it writes without a scope gets a name of its own
  (`MRBBC_OWN_<digest>_NAME`), as CRuby puts it in the instance's singleton class.
- **Refinements** are not scoped: `refine` adds the methods to the class for all files, so one that replaces an existing method is refused.
- **Keep-going probes.** Wrapping each part in a `begin`/`rescue` that prints the failure shows many blockers in one build. Most lines of
  such a log follow from a few causes, so fix the first of each kind and build again.
- **How far it goes.** The whole world with the keep-going wrapper (2026-12-24: 9427 parts, each run at its place in the recorded load order)
  compiles in about 11 minutes and runs to its end in under a minute; 82 parts fail, against 512 in the build before. 47 of them are
  one cause: Discourse's own attribute types (`:array`, `:symbol`) are registered in `config/initializers/`, which Rails `load`s, so the
  recorder lists those files among its scripts and not among the loaded features, and the world had none of them. Others are models that
  want a database, and `GitUtils`, which needs child process pipes.
- **Files that wait.** `scripts/discourse-world-sources.rb --waiting FILE` follows Rails' order instead: what
  `Rails.application.initialize!` loads (the initializers, the routes, `app/`, `lib/`, the plugins: 6300 parts) is written as `FILE#D`, then
  `config/environment.rb`. The runtime runs such a file at the first use of its constant (`Module#autoload`, which Zeitwerk calls), at its
  `require`, or at each `load`. FILE is a source that names them below the load path (`MRBBC_DEFERRED_FEATURES`). `tests/mrbbc/autoload`
  covers this, and the world is built this way.
- **Requests.** The booted world answers Discourse's pages by itself. `worlds/discourse/probe.rb` has the pages; the discovery run with
  it (`--probe`) records the templates and other strings that a page evaluates, so their units are in the world. Compare each page's
  headers and body with CRuby's answer from the same database, after taking out what differs between two runs of CRuby too (the CSP
  nonce, request ids, times). The generator's `meta` has the commit that `git rev-parse HEAD` prints, so take both answers at one commit.
  - The checkout must be ready for HTML pages: `pnpm install`, the JS bundles and the Ember build, libvips 8.18 or later, and
    `DISABLE_BOOTSNAP=1`. A request needs `REQUEST_URI`.
  - Letter avatars are drawn by Discourse's libvips worker, a program of its own: `DiscourseVips::WorkerProcess` spawns `RbConfig.ruby` with
    a UNIX socket and a pipe, so that part still needs a Ruby on the machine. The native side of the socket is the world's.

Open: `lambda { }` in a program that defines a `lambda` method makes a plain block; `exit` and `abort` cannot be rescued as SystemExit;
`Kernel#open`, `select`, `pp` and `printf` as functions; `undef_method` of `dup`/`hash` on an object with `method_missing` runs the builtin; reopening Fiber or
Method; UTF-8 in `String#inspect`; `String#size` and `length` count bytes, not characters; an `OpenStruct` loads but `OpenStruct.new` with
members stops at its alias of `define_singleton_method`; the extensions that are not linked (prism, socket, io/console and others).
