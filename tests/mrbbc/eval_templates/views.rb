# Action View's compiled templates: a method for each template, whose name holds digits of the run (its path's String#hash and an
# object_id), evaluated in an anonymous class and called by that name
class View
  def initialize = @buffer = +''
  def run(method, locals, buffer, &block) = public_send(method, locals, buffer, &block)
  def keyed(method, locals, buffer, **keys, &block) = public_send(method, locals, buffer, **keys, &block)
  def link(text) = "<#{text}>"
end

class Template
  SOURCES = {
    '_layouts_page_html_erb' => <<~'VIEW',
    def _layouts_page_html_erb__NAME(local_assigns, output_buffer, &_)
      @path = "layouts/page"; title = local_assigns[:title]; title = title;
      output_buffer << link(title) << yield(:body).to_s
      output_buffer
    end
    VIEW
    '_shared_row_html_erb' => <<~'VIEW'
    def _shared_row_html_erb__NAME(local_assigns, output_buffer, n: 1, &_)
      output_buffer << "row #{n} #{@path.inspect}"
      output_buffer
    end
    VIEW
  }

  def initialize(path) = @path = path
  def name = @name ||= "_#{@path}__#{@path.hash}_#{__id__}".tr('-', '_').sub('__', '_').to_sym
  def compile(mod)
    mod.module_eval(SOURCES.fetch(@path).sub(/\w+__NAME/, name.to_s), "#{@path}.erb", 0)
    self
  end
end

def template(mod, path) = Template.new(path).compile(mod)

views = Class.new(View)
page = template(views, '_layouts_page_html_erb')
row = template(views, '_shared_row_html_erb')
again = template(views, '_layouts_page_html_erb')
p page.name != again.name, page.name.to_s.start_with?('_')
v = views.new
p v.run(page.name, { title: 'a' }, +'') { |part| part }
p v.run(again.name, { title: 'b' }, +'') { nil }
p v.keyed(row.name, {}, +'', n: 3), v.run(row.name, {}, +'')
p v.respond_to?(page.name), View.new.respond_to?(page.name), views.method_defined?(row.name)

begin
  views.module_eval("def _shared_row_html_erb__12_34(local_assigns, output_buffer, n: 1, &_)\n  :other\nend\n") if ARGV[0]
rescue NotImplementedError
  puts 'refused'
end
