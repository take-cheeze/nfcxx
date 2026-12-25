- `scripts/world-discover.rb --probe FILE` runs FILE after the entry and records what it loads and compiles too; `scripts/discourse-discover.sh`
  passes `worlds/discourse/probe.rb` (requests to `/srv/status` and `/site.json`), whose serializers write methods as strings on first use.
