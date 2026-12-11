# redcarpet's Markdown renderer (the gem's C extension, unmodified), under CRuby and lowered
def show(label)
  value = yield
  puts "#{label}: #{value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

md = Redcarpet::Markdown.new(Redcarpet::Render::HTML.new)
show('heading') { md.render("# Title\n\nSome *em* and **strong** text.") }
show('list') { md.render("- one\n- two\n  - nested\n\n1. a\n2. b\n") }
show('code') { md.render("    indented\n\n`inline` code") }
show('link') { md.render('[x](http://example.com "t") <b>raw</b>') }
ext = Redcarpet::Markdown.new(Redcarpet::Render::HTML.new(escape_html: true), fenced_code_blocks: true, tables: true,
                              autolink: true, strikethrough: true)
show('fenced') { ext.render("```ruby\nputs 1\n```\n") }
show('table') { ext.render("| a | b |\n|---|---|\n| 1 | 2 |\n") }
show('autolink') { ext.render('see http://example.com and ~~old~~ <i>x</i>') }
show('toc') { Redcarpet::Markdown.new(Redcarpet::Render::HTML_TOC.new).render("# A\n## B\n# C\n") }

class Shout < Redcarpet::Render::HTML
  def header(text, level)
    "<h#{level}>#{text.upcase}</h#{level}>\n"
  end

  def emphasis(text)
    "_#{text}_"
  end
end
show('custom renderer') { Redcarpet::Markdown.new(Shout.new).render("# hi there\n\n*x*") }
show('render type') { md.render(1) }
