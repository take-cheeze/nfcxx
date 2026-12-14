class Vault
  def open(k)
    k + 1
  end

  private

  def secret(k)
    k * 2
  end
end

v = Vault.new
v.open(1)
v.secret(3)
