class V
  def pub; end
  private def priv; end
  protected def prot; end
end
[V.private_method_defined?(:priv), V.private_method_defined?(:pub), V.public_method_defined?(:pub),
 V.protected_method_defined?(:prot), V.public_method_defined?(:prot), SystemCallError.new(nil).message,
 SystemCallError.new("x").message]
