# A module's self.included(base) runs when a class includes it, and self.extended(obj) when an object extends it, after
# the module is in place (Discourse's Onebox::Mixins::GithubBody includes more modules into the class from its hook)
module Extra
  def extra = :extra
end

module Hooked
  def self.included(base)
    base.include(Extra)
    $log << "included in #{base}"
  end

  def self.extended(obj)
    $log << "extended #{obj.class}"
  end

  def hooked = :hooked
end

$log = []
class Widget
  include Hooked
end
o = Object.new
o.extend(Hooked)
[$log, Widget.new.extra, Widget.new.hooked, o.hooked, Widget.include?(Extra)]
