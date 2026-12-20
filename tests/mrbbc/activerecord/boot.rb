# The reference entry of the ActiveRecord closed-program experiments (docs/notes/discourse-closed-world-audit.md, "ActiveRecord as a closed program"):
# a closed program has no autoload, so every pending autoload of the frameworks is forced before the source list is taken.
require 'active_record'
ActiveSupport.eager_load!
ActiveRecord.eager_load!
# force every pending autoload (a closed program has no autoload: its files must all be in the list)
seen = {}
walk = lambda do |mod|
  next if seen[mod.object_id]
  seen[mod.object_id] = true
  mod.constants(false).each do |c|
    if mod.autoload?(c)
      begin
        mod.const_get(c)
      rescue LoadError, StandardError, NotImplementedError
        next
      end
    end
    v = (mod.const_get(c) rescue nil)
    walk.call(v) if Module === v && Module.instance_method(:name).bind_call(v).to_s.start_with?('Active', 'Concurrent', 'I18n', 'TZInfo')
  end
end
%w[ActiveSupport ActiveModel ActiveRecord ActiveRecord::Base].each { |n| walk.call(Object.const_get(n)) }
def run
  puts ActiveRecord::VERSION::STRING
end
run
