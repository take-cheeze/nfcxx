module BeforeKernel
  def kernel_probe
    :before
  end
end

Object.include BeforeKernel
kernel_before = Object.ancestors[-2]

module Kernel
  KERNEL_PROBE_VALUE = :reopened

  def kernel_probe
    :kernel
  end

  def kernel_only
    :first
  end
end

module Kernel
  def kernel_only
    KERNEL_PROBE_VALUE
  end
end

object = Object.new
[kernel_before.equal?(Kernel), object.is_a?(Kernel), object.kernel_probe, object.kernel_only, 1.kernel_only, Object.ancestors]
