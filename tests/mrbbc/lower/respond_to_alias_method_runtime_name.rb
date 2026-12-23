# alias_method of respond_to?: the new name tests a run-time name too (a literal one keeps the program's table as it was).
class RtmK
  alias_method :knows?, :respond_to?
  def rtm_one; 1; end
  def rtm_two; 2; end
  def rtm_end; 0; end
end
pre = %w[rtm_].first
o = RtmK.new
[o.knows?(pre + "one"), o.knows?((pre + "two").to_sym), o.knows?(pre + "nope"), o.knows?(:rtm_end), o.public_send(:knows?, pre + "one")]
