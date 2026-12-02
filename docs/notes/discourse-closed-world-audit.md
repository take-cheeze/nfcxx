# Discourse closed-world audit

Source: the production boot discovery (`scripts/discourse-discover.sh`, RAILS_ENV=production, pinned commit in
`worlds/discourse/PIN`, overlays 0001 and 0002). The boot returns (`entry_returned: true`, no failure), but the manifest
records `closed_world: false`: it lists what was compiled and loaded, not what is closed.

Regenerate the figures with `ruby scripts/discourse-closed-world-audit.rb build/discourse-discovery/manifest.json`.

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
