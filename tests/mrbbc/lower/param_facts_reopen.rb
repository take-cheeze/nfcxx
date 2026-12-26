# PARAM_FACTS: self of a runtime class that the program reopens is not taken for a plain object (self_is_object).
class Set
  def set_note = [@note, @other, @third].compact.size
end
class Time
  def time_note = [@note, @other, @third].compact.size
end
class Own
  def own_note = [@note, @other ||= 5, @third].compact.size
end
[Set.new([1]).set_note, Time.at(0).time_note, Own.new.own_note]
