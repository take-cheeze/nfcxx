#!/usr/bin/env bash
# Native mrbbc script world: scripts/nfcxx-link.rb's steps (records-rm, cleanup, compile-clean) compiled as the driver's helper
# (scripts/nfcxx-link-core.rb and scripts/nfcxx-link-main.rb, build/mrbbc-scripts/nfcxx-link) against the Ruby script. Each case
# runs both in a fresh directory set up the same way (tests/bc2cpp/mrbbc_fixture_world.rb): stdout, stderr, status and the files
# left must match.
set -euo pipefail
cd "$(dirname "$0")/../.."
exec "${BC2CPP_RUBY:-ruby}" - <<'RUBY'
require_relative 'tests/bc2cpp/mrbbc_fixture_world'

w = MrbbcFixtureWorld.new('nfcxx_link', sources: %w[scripts/nfcxx-link-core.rb scripts/nfcxx-link-main.rb],
                                        reference: 'scripts/nfcxx-link.rb')
file = ->(dir, *names) { names.each { |n| FileUtils.mkdir_p(File.dirname(File.join(dir, n))); File.write(File.join(dir, n), n) } }

# records-rm
w.check('records-rm: the .ii of each .o', %w[records-rm -- a.o b.o c.txt sub/d.o]) { |d| file.(d, 'a.ii', 'b.ii', 'c.ii', 'a.o', 'sub/d.ii', 'sub/d.ti') }
w.check('records-rm: no .ii', %w[records-rm -- a.o x.o]) { |d| file.(d, 'a.o') }
w.check('records-rm: no files', %w[records-rm --])
w.check('records-rm: no --', %w[records-rm a.o]) { |d| file.(d, 'a.ii') }
w.check('records-rm: nothing at all', %w[records-rm])
w.check('records-rm: a directory stops it', %w[records-rm -- a.o b.o c.o]) { |d| file.(d, 'a.ii', 'c.ii'); Dir.mkdir(File.join(d, 'b.ii')) }
w.check('records-rm: a dangling link', %w[records-rm -- a.o]) { |d| File.symlink('nowhere', File.join(d, 'a.ii')) }
w.check('records-rm: a link to a directory', %w[records-rm -- a.o]) { |d| Dir.mkdir(File.join(d, 'dir')); File.symlink('dir', File.join(d, 'a.ii')) }
w.check('records-rm: an option name', %w[records-rm -- -f.o -x.o a.o]) { |d| file.(d, 'a.ii') }
w.check('records-rm: a long option name', %w[records-rm -- --bogus=1.o a.o]) { |d| file.(d, 'a.ii') }
w.check('records-rm: .o alone', %w[records-rm -- .o]) { |d| file.(d, '.ii') }
w.check('records-rm: under a file', %w[records-rm -- f/x.o]) { |d| file.(d, 'f') }
w.check('records-rm: spaces and newlines', ['records-rm', '--', "a b.o", "c\nd.o"]) { |d| file.(d, 'a b.ii', "c\nd.ii") }
w.check('records-rm: absolute paths', ->(d) { ['records-rm', '--', "#{d}/a.o", "#{d}/missing/b.o"] }) { |d| file.(d, 'a.ii') }

# a .ii that cannot be removed (an immutable file: rm's strerror text, here EPERM), where chattr can make one (root)
probe = File.join(Dir.tmpdir, "nfcxx-link-chattr-#{Process.pid}")
File.write(probe, '')
if system('chattr', '+i', probe, err: File::NULL)
  system('chattr', '-i', probe)
  w.check('records-rm: an rm that fails', %w[records-rm -- a.o b.o c.o], after: ->(d) { system('chattr', '-i', File.join(d, 'b.ii')) }) do |d|
    file.(d, 'a.ii', 'b.ii', 'c.ii')
    system('chattr', '+i', File.join(d, 'b.ii'))
  end
else
  puts 'note: chattr +i is not available here; the failing-rm case is left out'
end
File.delete(probe)

# cleanup
w.check('cleanup: all three', %w[cleanup 0 eccp cuda ctmp]) { |d| file.(d, 'eccp/x.c', 'cuda/y/z', 'ctmp/a', 'keep') }
w.check('cleanup: keep the eccp directory', %w[cleanup 1 eccp cuda ctmp]) { |d| file.(d, 'eccp/x.c', 'cuda/y', 'ctmp/a') }
w.check('cleanup: unset ones', ['cleanup', '0', '', '', '']) { |d| file.(d, 'eccp/x.c') }
w.check('cleanup: missing ones', %w[cleanup 0 gone1 gone2 gone3])
w.check('cleanup: files and links', %w[cleanup 0 f link ctmp]) { |d| file.(d, 'f', 'target/x'); File.symlink('target', File.join(d, 'link')) }
w.check('cleanup: KEEP other than 0', %w[cleanup yes eccp cuda ctmp]) { |d| file.(d, 'eccp/x.c') }
w.check('cleanup: absolute', ->(d) { ['cleanup', '0', "#{d}/eccp", '', "#{d}/c"] }) { |d| file.(d, 'eccp/a/b/c', 'c/d') }
w.check('cleanup: too few', %w[cleanup 0 eccp]) { |d| file.(d, 'eccp/x.c') }
w.check('cleanup: too many', %w[cleanup 0 a b c d]) { |d| file.(d, 'a/x') }

# compile-clean
w.check('compile-clean: -o stem first', %w[compile-clean out.o a.cpp b.cpp]) { |d| file.(d, 'out.ii', 'out.ti', 'a.ii', 'b.ii', 'b.ti', 'c.ii') }
w.check('compile-clean: -o without a dot', %w[compile-clean out a.cpp]) { |d| file.(d, 'out.ii', 'a.ii', 'a.ti') }
w.check('compile-clean: directories in the names', %w[compile-clean obj/x.o src/a.b.cpp lib/c]) { |d| file.(d, 'obj/x.ii', 'x.ii', 'a.b.ii', 'c.ii', 'c.ti', 'lib/c.ii') }
w.check('compile-clean: dotted directory', %w[compile-clean o.d/out a.d/b]) { |d| file.(d, 'o.ii', 'o.d/out.ii', 'b.ii') }
w.check('compile-clean: only OUT', %w[compile-clean out.o]) { |d| file.(d, 'out.ii') }
w.check('compile-clean: nothing', %w[compile-clean])
w.check('compile-clean: an option source', %w[compile-clean out.o -x.cpp a.cpp]) { |d| file.(d, 'out.ii', 'a.ii') }
w.check('compile-clean: an option source later', %w[compile-clean out.o a.cpp --help]) { |d| file.(d, 'out.ii', 'a.ii') }
w.check('compile-clean: a directory record', %w[compile-clean out.o a.cpp]) { |d| Dir.mkdir(File.join(d, 'out.ii')); file.(d, 'out.ti') }
w.check('compile-clean: a trailing slash', %w[compile-clean x src/]) { |d| file.(d, 'src.ii') }
w.check('compile-clean: hidden names', %w[compile-clean .o .hidden]) { |d| file.(d, '.ii', '.hidden.ii', '.ti') }

# the command
w.check('no command', [])
w.check('a bad command', %w[link a b])
w.check('a bad command with quotes', ["say \"hi\"\n\t"])
w.check('a bad command, not UTF-8', ["\xff\x01".b])

w.bench(%w[records-rm -- a.o b.o]) { |d| file.(d, 'a.ii') }
exit w.finish
RUBY
