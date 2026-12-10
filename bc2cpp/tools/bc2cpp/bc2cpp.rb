#!/usr/bin/env ruby
# frozen_string_literal: true

require_relative 'backend'

exit Bc2cppBackend.run(ARGV) if $PROGRAM_NAME == __FILE__
