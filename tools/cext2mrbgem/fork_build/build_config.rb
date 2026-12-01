# Host build of the repo's mruby fork for the cext2mrbgem compile checks: the fork's own host build config, without
# mruby-onig-regexp (its Onigmo tarball is not in the fork, and no oniguruma headers are installed here). No converted
# gem uses Regexp.
MRuby::Build.new do |conf|
  toolchain :gcc
  conf.gembox File.join(__dir__, 'nfcx_default')
  conf.enable_test rescue nil
end
