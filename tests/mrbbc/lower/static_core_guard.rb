class String
  def blank?
    strip.empty?
  end

  def present?
    !blank?
  end

  def my_tag
    "str"
  end
end

class NilClass
  def present?
    false
  end
end

class MyStr < String
  def my_tag
    "sub"
  end
end

r = ["hi".present?, "  ".present?, nil.present?]
items = ["ok", " ", nil]
r << items.map { |x| x.present? }

begin
  123.present?
rescue NoMethodError
  r << "fallback_ok"
end

r << "a".my_tag
r << MyStr.new("a").my_tag
r
