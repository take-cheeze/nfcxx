# Array#reject! with a Symbol's block, and respond_to? of an object for the methods of a module it was extended with.
module RbsTags
  def rbs_tags = [1, nil, 2, nil]
end
class RbsLog; end
rbs_a = [1, nil, 2, nil, 3]
rbs_out = [rbs_a.reject!(&:nil?), rbs_a, rbs_a.reject!(&:nil?), [].reject!(&:nil?)]
rbs_log = RbsLog.new
rbs_other = RbsLog.new
rbs_out << rbs_log.respond_to?(:rbs_tags)
rbs_log.extend(RbsTags)
rbs_out << rbs_log.respond_to?(:rbs_tags) << rbs_other.respond_to?(:rbs_tags)
rbs_out << rbs_log.rbs_tags.reject!(&:nil?)
rbs_out << (begin
  [3, 4].reject!(&:rbs_unknown)
rescue NoMethodError
  :none
end)
rbs_out
