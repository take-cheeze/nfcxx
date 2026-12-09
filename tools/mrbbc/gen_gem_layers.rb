# Generates tools/mrbbc/mrbbc_gem_layers.inc: which mrbgem of an mruby source tree defines which method and which class, for
# mrbbc_lower's gem layers (--without-gem, --gems; docs/notes/mrbbc-pathb.md, "mrbgem layers").
#
#   ruby tools/mrbbc/gen_gem_layers.rb MRUBY_TREE > tools/mrbbc/mrbbc_gem_layers.inc
#
# The table is mrbbc's own data: this repository has no mruby submodule, and mrbbc_lower and the runtime never read an mruby
# tree. Regenerate it only to follow a new mruby, from a checkout of the fork (take-cheeze/mruby; the pinned bc2cpp world's
# build/bc2cpp/rpg-maker-clone/3rd/mruby, from tests/bc2cpp/fetch.sh, is one). The header records the tree's commit.
#
# A method's providers are read from the C sources (the mrb_define_*method* calls, mrb_define_alias, with the class each
# call's receiver variable was assigned from) and from the mrblib Ruby files (the defs in class and module bodies, read with
# Prism). The core (src/ and mrblib/) is gem -1: it cannot be removed. A gem's dependencies are its mrbgem.rake's
# add_dependency calls. The ancestors of the builtin classes are listed below by hand (mruby's, as its sources set them up).
require "prism"

abort "usage: gen_gem_layers.rb MRUBY_TREE > tools/mrbbc/mrbbc_gem_layers.inc" unless ARGV.size == 1
root = ARGV[0]
abort "#{root}: no mrbgems directory (an mruby source tree is needed)" unless Dir.exist?("#{root}/mrbgems")
commit = IO.popen(["git", "-C", root, "rev-parse", "HEAD"], err: File::NULL, &:read).to_s.strip
commit = "unknown commit" if commit.empty?

# gems that define nothing a lowered program calls, or that are tools
SKIP = /\Amruby-(bin-|test\z|compiler\z|require\z)/

MRB_FIELDS = {
  "object_class" => "Object", "kernel_module" => "Kernel", "string_class" => "String", "proc_class" => "Proc",
  "float_class" => "Float", "eException_class" => "Exception", "module_class" => "Module", "eStandardError_class" =>
  "StandardError", "class_class" => "Class", "hash_class" => "Hash", "array_class" => "Array", "range_class" => "Range",
  "nil_class" => "NilClass", "true_class" => "TrueClass", "symbol_class" => "Symbol", "fixnum_class" => "Integer",
  "integer_class" => "Integer", "false_class" => "FalseClass", "comparable_module" => "Comparable",
  "basic_object_class" => "BasicObject"
}.freeze

GemMethodRow = Struct.new(:gem, :owner, :name, :singleton)
methods = []
classes = [] # [gem, name]
warnings = []

def sym_name(expr)
  case expr
  when /\AMRB_SYM\((\w+)\)\z/ then $1
  when /\AMRB_SYM_Q\((\w+)\)\z/ then "#{$1}?"
  when /\AMRB_SYM_B\((\w+)\)\z/ then "#{$1}!"
  when /\AMRB_SYM_E\((\w+)\)\z/ then "#{$1}="
  when /\A"([^"]+)"\z/ then $1
  end
end

# The variables an init function assigns a class to, in source order (a later assignment of the same variable, in another
# function, replaces it). class.c's boot classes are assigned through boot_defclass.
BOOT = { "bob" => "BasicObject", "obj" => "Object", "mod" => "Module", "cls" => "Class" }.freeze

def scan_c(path, gem, methods, classes, warnings)
  src = File.read(path, encoding: "UTF-8").scrub.gsub(%r{/\*.*?\*/}m, "").gsub(%r{//[^\n]*}, "")
  vars = File.basename(path) == "class.c" && gem.nil? ? BOOT.dup : {}
  klass = /\Amrb_(?:define|class|module)_(?:class|module|get)(?:_id)?\s*\(\s*mrb\s*,\s*"(\w+)"/
  resolve = lambda do |expr|
    expr = expr.strip
    if expr =~ /\Amrb->(\w+)\z/ then MRB_FIELDS[$1] || vars[$1]
    elsif expr =~ klass then $1
    elsif expr =~ /\A\w+\z/ then vars[expr]
    end
  end
  event = /(?<assign>(?:[\w>\-]+\s*=\s*)+)(?<rhs>mrb_(?<dk>define_class|define_module|class_get|module_get)\s*\(\s*mrb\s*,\s*"(?<cname>\w+)"|mrb->\w+\s*;)
          |(?<bare>mrb_define_(?:class|module)\s*\(\s*mrb\s*,\s*"(?<bname>\w+)")
          |mrb_define_(?<kind>method|class_method|module_function|singleton_method|method_raw|method_id)\s*\(\s*mrb\s*,\s*
           (?<recv>mrb_(?:class|module)_get\s*\(\s*mrb\s*,\s*"\w+"\s*\)|[\w>\-]+)\s*,\s*(?<mname>"[^"]+"|MRB_SYM\w*\(\w+\))
          |mrb_define_alias\s*\(\s*mrb\s*,\s*(?<arecv>[\w>\-]+)\s*,\s*"(?<aname>[^"]+)"/x
  src.scan(event) do
    m = Regexp.last_match
    if m[:assign]
      lhs = m[:assign].scan(/([\w>\-]+)\s*=/).flatten
      if m[:cname]
        lhs.each { |v| vars[v.sub(/\Amrb->/, "")] = m[:cname] }
        classes << [gem, m[:cname]] if m[:dk].start_with?("define") && gem
      else
        target = resolve.(m[:rhs].delete_suffix(";"))
        lhs.each { |v| target ? vars[v] = target : vars.delete(v) }
      end
    elsif m[:bare]
      classes << [gem, m[:bname]] if gem
    elsif m[:kind]
      owner = resolve.(m[:recv])
      name = sym_name(m[:mname])
      next warnings << "#{path}: #{m[:kind]} on #{m[:recv]}: class unknown" if owner.nil?
      next warnings << "#{path}: #{m[:kind]} of #{m[:mname]}: name unknown" if name.nil?
      kind = m[:kind]
      methods << GemMethodRow.new(gem, owner, name, false) if %w[method module_function method_raw method_id].include?(kind)
      methods << GemMethodRow.new(gem, owner, name, true) if %w[class_method module_function singleton_method].include?(kind)
    else
      owner = resolve.(m[:arecv])
      owner ? methods << GemMethodRow.new(gem, owner, m[:aname], false) : warnings << "#{path}: alias on #{m[:arecv]}: class unknown"
    end
  end
end

# The defs of the class and module bodies of a Ruby file (owner: the body's constant path, its last name; `class << self` and
# `def self.x` are singleton methods). A top-level def is Object's. alias and alias_method copy a name in the same body.
def scan_rb(path, gem, methods, classes, core_classes)
  walk = lambda do |node, owner, singleton|
    return unless node.is_a?(Prism::Node)
    case node
    when Prism::ClassNode, Prism::ModuleNode
      name = node.constant_path.slice.split("::").last
      top = owner == "Object" && node.constant_path.is_a?(Prism::ConstantReadNode)
      classes << [gem, name] if gem && top && !core_classes.include?(name)
      walk.(node.body, name, false)
      return
    when Prism::SingletonClassNode
      walk.(node.body, owner, true) if node.expression.is_a?(Prism::SelfNode)
      return
    when Prism::DefNode
      methods << GemMethodRow.new(gem, owner, node.name.to_s, singleton || node.receiver.is_a?(Prism::SelfNode))
      return
    when Prism::AliasMethodNode
      methods << GemMethodRow.new(gem, owner, node.new_name.slice.delete_prefix(":"), singleton)
    when Prism::CallNode
      if %w[alias_method attr_reader attr_accessor attr_writer].include?(node.name.to_s) && node.receiver.nil? && node.arguments
        names = node.arguments.arguments.grep(Prism::SymbolNode).map(&:unescaped)
        names = names.first(1) if node.name == :alias_method
        names.each do |n|
          methods << GemMethodRow.new(gem, owner, n, singleton) unless node.name == :attr_writer
          methods << GemMethodRow.new(gem, owner, "#{n}=", singleton) if %i[attr_accessor attr_writer].include?(node.name)
        end
      end
    end
    node.compact_child_nodes.each { |child| walk.(child, owner, singleton) }
  end
  walk.(Prism.parse_file(path).value, "Object", false)
end

gems = Dir.children("#{root}/mrbgems").select { |g| File.exist?("#{root}/mrbgems/#{g}/mrbgem.rake") }.reject { |g| g =~ SKIP }.sort
deps = gems.to_h do |g|
  rake = File.read("#{root}/mrbgems/#{g}/mrbgem.rake")
  [g, rake.scan(/add_dependency\s*\(?\s*['"]([\w-]+)['"]/).flatten.select { |d| gems.include?(d) }.uniq]
end

Dir["#{root}/src/*.c"].sort.each { |f| scan_c(f, nil, methods, classes, warnings) }
core_classes = %w[Object BasicObject Module Class Kernel Comparable Enumerable NilClass TrueClass FalseClass Numeric Integer
                  Float String Symbol Array Hash Range Proc Exception StandardError GC]
Dir["#{root}/mrblib/*.rb"].sort.each { |f| scan_rb(f, nil, methods, classes, core_classes) }
gems.each do |g|
  Dir["#{root}/mrbgems/#{g}/{src,core}/**/*.c"].sort.each { |f| scan_c(f, g, methods, classes, warnings) }
  Dir["#{root}/mrbgems/#{g}/mrblib/**/*.rb"].sort.each { |f| scan_rb(f, g, methods, classes, core_classes) }
end
warnings.each { |w| warn "gen_gem_layers: #{w}" }

# A class a gem defines and the core does not: hidden from the program (NameError) when every gem defining it is removed.
gem_classes = classes.uniq.reject { |_, name| core_classes.include?(name) }
methods = methods.uniq

# The ancestors of the builtin classes (their method resolution order, modules included); a class not listed has
# [itself, Object, Kernel, BasicObject], a module not listed [itself]. Modules are listed in MODULES.
OBJ = %w[Object Kernel BasicObject].freeze
ANCESTORS = {
  "BasicObject" => %w[BasicObject], "Object" => OBJ, "Module" => %w[Module] + OBJ, "Class" => %w[Class Module] + OBJ,
  "Numeric" => %w[Numeric Comparable] + OBJ, "Integer" => %w[Integer Integral Numeric Comparable] + OBJ,
  "Float" => %w[Float Integral Numeric Comparable] + OBJ, "Complex" => %w[Complex Numeric Comparable] + OBJ,
  "Rational" => %w[Rational Numeric Comparable] + OBJ, "String" => %w[String Comparable] + OBJ,
  "Symbol" => %w[Symbol Comparable] + OBJ, "Array" => %w[Array Enumerable] + OBJ, "Hash" => %w[Hash Enumerable] + OBJ,
  "Range" => %w[Range Enumerable] + OBJ, "Struct" => %w[Struct] + OBJ, "Time" => %w[Time Comparable] + OBJ,
  "Enumerator" => %w[Enumerator Enumerable] + OBJ, "IO" => %w[IO Enumerable] + OBJ, "File" => %w[File IO Enumerable] + OBJ,
  "StringIO" => %w[StringIO Enumerable] + OBJ, "Method" => %w[Method] + OBJ, "UnboundMethod" => %w[UnboundMethod] + OBJ,
  "StandardError" => %w[StandardError Exception] + OBJ
}.freeze
MODULES = %w[Kernel Comparable Enumerable Integral Math ObjectSpace GC Encoding].freeze

def c_str(s) = "\"#{s.gsub("\\", "\\\\\\\\").gsub('"', '\"')}\""

gem_index = gems.each_with_index.to_h
owners = (methods.map(&:owner) + ANCESTORS.keys + gem_classes.map(&:last)).uniq.sort
puts "// Generated by tools/mrbbc/gen_gem_layers.rb from the mruby fork at #{commit}; do not edit. Its mrbgems, the methods"
puts "// each defines (gem -1: the core) and the classes each defines, for mrbbc_lower's gem layers (mrb_lower.cpp)."
puts "static const GemSpec kGemSpecs[] = {"
gems.each { |g| puts "    {#{c_str(g)}, #{c_str(deps[g].join(' '))}}," }
puts "};"
puts "static const GemMethod kGemMethods[] = {"
methods.sort_by { |m| [m.owner, m.singleton ? 1 : 0, m.name, m.gem ? gem_index[m.gem] : -1] }.each do |m|
  puts "    {#{m.gem ? gem_index[m.gem] : -1}, #{c_str(m.owner)}, #{c_str(m.name)}, #{m.singleton}},"
end
puts "};"
puts "static const GemClass kGemClasses[] = {"
gem_classes.sort_by { |g, n| [n, gem_index[g]] }.each { |g, n| puts "    {#{gem_index[g]}, #{c_str(n)}}," }
puts "};"
puts "static const GemAncestors kGemAncestors[] = {"
owners.each do |o|
  chain = ANCESTORS[o] || (MODULES.include?(o) ? [o] : [o] + OBJ)
  puts "    {#{c_str(o)}, #{MODULES.include?(o)}, #{c_str(chain.join(' '))}},"
end
puts "};"
