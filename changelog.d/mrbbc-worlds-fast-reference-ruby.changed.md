The mrbbc script worlds start their CRuby reference without Bundler: under `bundle exec` each per-case `ruby` re-resolved
the Gemfile (~130 ms a run, thousands of runs a world). The reference now runs with `--disable-gems` and the bundle's
resolved load path as `-I` flags, so it loads the same gem versions (`bc2cpp/tools/script_world/reference_ruby.rb`;
`BC2CPP_REFERENCE_RUBY_BUNDLER=1` restores the old command).
