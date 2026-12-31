# CORE_REDEF: an alias whose new name is a core method of the reopened class defines it again (String#upcase).
class String
  def shout = downcase
  alias upcase shout
end
"Ab".upcase
