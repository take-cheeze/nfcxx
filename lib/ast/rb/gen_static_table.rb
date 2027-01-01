#!/usr/bin/env ruby
# frozen_string_literal: true

# nfcast-rb's static table (nfcast_rb_static.hpp): an NFCAST_RB_STATIC_FN line for each function and an
# NFCAST_RB_STATIC_OBJ line for each object a C header declares under a name prefix, sorted by name. Variadic functions
# are left out (a module does not call them: the lowering passes argument vectors).
# So are PREFIXrc_*: only a counting runtime (MRBBC_RC, MRBBC_RC_VERIFY) defines them, and no module calls them.
# So are PREFIXworkers_available / PREFIXworker_*: only a threaded runtime (MRBBC_THREADS) declares them.
#
#   ruby lib/ast/rb/gen_static_table.rb OUT.inc PREFIX HEADER...      (e.g. mrbbc_ tests/mrbbc/runtime/mrbrt.h)
out, prefix, *headers = ARGV
abort "usage: #{$PROGRAM_NAME} OUT.inc PREFIX HEADER..." if headers.empty?
fns = {}
objs = {}
headers.each do |h|
  # the declarations at file scope: comments, preprocessor lines, extern "C" and brace blocks (struct bodies, inline functions)
  # taken out
  text = File.read(h).gsub(%r{/\*.*?\*/}m, ' ').gsub(%r{//[^\n]*}, ' ').gsub(/^\s*#[^\n]*(?:\\\n[^\n]*)*/, ' ')
  text = text.gsub(/extern\s*"C"\s*\{/, ' ')
  text = text.gsub(/\b(?:struct|union|enum)\b[^;{}]*\{[^{}]*\}/m, 'struct ;') while text.match?(/\b(?:struct|union|enum)\b[^;{}]*\{[^{}]*\}/m)
  text = text.gsub(/\{[^{}]*\}/m, ';') while text.match?(/\{[^{}]*\}/m) # inline functions' bodies
  text.split(';').each do |decl|
    decl = decl.gsub(/\s+/, ' ').strip
    next if decl.start_with?('typedef')
    head, paren, rest = decl.partition('(')
    if !paren.empty? && (m = head.match(/\b(#{prefix}\w+)\s*\z/))
      # a function: its name right before the first parenthesis (a function-pointer parameter comes after it)
      fns[m[1]] = true unless rest.include?('...') || m[1].start_with?("#{prefix}rc_", "#{prefix}worker_", "#{prefix}workers_")
    elsif paren.empty? && decl.start_with?('extern')
      decl.scan(/\b(#{prefix}\w+)\s*(?:\[[^\]]*\])?\s*(?:,|\z)/) { |(name)| objs[name] = true }
    end
  end
end
lines = fns.keys.map { |n| [n, "NFCAST_RB_STATIC_FN(#{n})"] } + objs.keys.map { |n| [n, "NFCAST_RB_STATIC_OBJ(#{n})"] }
File.write(out, lines.sort_by(&:first).map { |_, l| "#{l}\n" }.join)
