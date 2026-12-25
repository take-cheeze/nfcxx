# Nokogiri's C extension without the gem's Ruby part: libxml2's documents, nodes, XPath and SAX, and the Gumbo HTML5 parser
module Nokogiri
  module XML
    class Document
      def decorate(node) = nil
    end

    class Node
      def initialize(*) = nil
      def [](name) = get(name)
    end

    class SyntaxError
      attr_reader :line
    end

    class NodeSet
      def initialize(document, list = []) = @document = document
      def names = (0...length).map { |i| self[i].node_name }
    end

    module SAX
      class Parser
        attr_accessor :document
      end
    end
  end
end

def show(label)
  value = yield
  puts "#{label}: #{value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

doc = Nokogiri::XML::Document.read_memory("<r><i n='1'>a</i><i n='2'>b&amp;c</i><!-- x --></r>", nil, nil, 0)
root = doc.root
show('root') { [root.node_name, root.node_type, root.children.names, root.path] }
show('child') { root.child.next_sibling.content }
show('attribute') { [root.child['n'], root.child.key?('n'), root.child.key?('m')] }
show('xpath') { Nokogiri::XML::XPathContext.new(root).evaluate('//i[@n > 1]', nil).names }
show('xpath number') { Nokogiri::XML::XPathContext.new(root).evaluate('count(//i)', nil) }
show('xpath string') { Nokogiri::XML::XPathContext.new(root).evaluate('string(//i[2])', nil) }
show('rename') { root.child.node_name = 'j'; root.children.names }
show('unlink') { root.child.unlink; root.children.names }
show('new node') { n = Nokogiri::XML::Node.new('k', doc); n.native_content = 'new'; [n.content, n.parent.nil?] }

html = Nokogiri::HTML4::Document.read_memory('<p class=x>one<br>two', nil, 'UTF-8', 2145)
show('html4') { Nokogiri::XML::XPathContext.new(html.root).evaluate('//p', nil).names }
GC.start
show('after a collection') { [root.children.names, html.root.content] }
