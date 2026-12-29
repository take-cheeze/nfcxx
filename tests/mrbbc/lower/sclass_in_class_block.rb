module SClassBlockMod
  Endpoint = Struct.new(:region) do
    class << self
      PARAM_MAP = { "Region" => :region }.freeze
    end
  end
end

r = [SClassBlockMod::Endpoint.new("us-east-1").region]
i = 0
while i < 3
  i += 1
  if i == 2
    r << i
    return r
  end
end
r
