class Time
  def blank?
    false
  end

  def day_label
    "day #{utc.day}"
  end
end
t = Time.at(0)
[t.blank?, t.day_label, Time.at(86400 * 3).utc.day_label, t.respond_to?(:blank?), t.is_a?(Time)]
