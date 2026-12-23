# rinku's C extension (unmodified), under CRuby and lowered
require 'rinku'
puts Rinku.auto_link('see http://example.com/a?b=1 and mail me@example.com.')
puts Rinku.auto_link('<a href="http://x.org">http://x.org</a> www.example.org', :urls)
