class StringClassParent
end
class StringClassChild < StringClassParent
end
result = [String === "text", String === nil, String === 4, "text".is_a?(String), Object.const_get(:String) == String, StringClassParent === StringClassChild.new, StringClassChild === StringClassParent.new]
result
