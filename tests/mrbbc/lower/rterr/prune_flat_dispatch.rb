class Box
  def hidden = :found
  def visible = :live
end

box = Box.new
raise "live dispatch failed" unless box.visible == :live
box.__send__(%w[hid den].join)
