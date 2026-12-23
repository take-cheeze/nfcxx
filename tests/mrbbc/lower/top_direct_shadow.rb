# TOP_DIRECT does not hold where something precedes Object on a caller's chain: a class or module with a method of the
# name, a singleton method of the module that calls.
def label = :top
def tag = :top_tag
def run_label = label
def run_tag = tag
class Node
  def label = :node
  def via_self = label
  def via_top = run_label
end
class Plain
  def via_self = label
  def via_top = run_label
  def tagged = tag
end
module Marks
  def self.tag = :marks_tag
  def self.run = tag
  def self.label_of = label
end
[run_label, run_tag, Node.new.via_self, Node.new.via_top, Plain.new.via_self, Plain.new.via_top, Plain.new.tagged,
 Marks.run, Marks.label_of, [1, 2].size]
