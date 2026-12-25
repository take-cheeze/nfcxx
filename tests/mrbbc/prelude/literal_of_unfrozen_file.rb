# A literal of a file with no frozen_string_literal comment is a new String at each run, whatever the files before it say.
class S
  def attributes
    _fast
  rescue NameError
    method = "def _fast\n"
    method << "  1\n"
    [:a].each { |k| method << "  #{k}\n" }
    method << "end"
    method
  end
end
p S.new.attributes, S.new.attributes
