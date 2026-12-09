# frozen_string_literal: true
# Loaded with ruby -r into the Ruby steps of a ScriptWorldMrbbcBuild build whose caller wants the build's inputs: at exit, the
# process appends the files it loaded (and its main script) to $MRBBC_BUILD_FEATURES, one per line.
at_exit do
  path = ENV.fetch('MRBBC_BUILD_FEATURES', '')
  File.open(path, 'a') { |f| f.puts($LOADED_FEATURES, File.expand_path($PROGRAM_NAME)) } unless path.empty?
end
