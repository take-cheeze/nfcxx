class TokenProxy
  def method_missing(m, *a, **kw)
    [m, a, kw[:user_agent], kw[:path]]
  end
end

a = [1, 2, 3]
a.rotate!(1)
[a, TokenProxy.new.rotate!(user_agent: "ua", path: "/")]
