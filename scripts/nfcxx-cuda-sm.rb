# nfcxx-cuda-sm.rb: the SM device code is built for when NFCXX_SM is unset (scripts/nfcxx-cuda-device.rb, nfcxx-cuda-live.rb,
# cuda-cub.rb). docs/notes/gpu.md, "Device image".

# NFCXX_SM unset when the driver runs a plan: the SM of the machine's first GPU, as nvcc's -arch=native (8.6 -> 86; 9.0
# and later get the arch-specific target, 12.0 -> 120a, which llama.cpp's Blackwell MMA needs), so that what is built runs
# on the machine that built it. The compute capability comes from nvidia-smi, or else from the CUDA driver (libcuda.so.1
# through Fiddle: nvidia-smi fails on its own when NVML and the kernel module differ in version, after a driver update
# before a reboot, while CUDA still works). nil (the default, 75) without a GPU or with NFCXX_SM_DETECT=0; with a GPU
# that neither answers for, a warning says so. Asked once per process.
def detected_sm(env)
  return nil unless env.fetch("NFCXX_SM", "").empty? && env["NFCXX_SM_DETECT"] != "0"
  return $nfcxx_detected_sm if defined?($nfcxx_detected_sm)
  smi = begin
    IO.popen(["nvidia-smi", "--query-gpu=compute_cap", "--format=csv,noheader"], err: File::NULL, &:read)
  rescue SystemCallError
    nil
  end
  m = smi&.lines&.first&.match(/\A\s*(\d+)\.(\d)\s*\z/)
  major, minor = m ? [m[1].to_i, m[2].to_i] : libcuda_compute_capability
  if major.nil? && (smi || File.exist?("/proc/driver/nvidia/version"))
    $stderr.puts "nfcxx: warning: no compute capability from nvidia-smi or libcuda; device code is for sm_75 (set NFCXX_SM)"
  end
  $nfcxx_detected_sm = major && "#{major}#{minor}#{major >= 9 ? "a" : ""}"
end

# The first device's compute capability from the CUDA driver API (cuInit, cuDeviceGet, cuDeviceGetAttribute with
# CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR 75 and _MINOR 76), or nil (no Fiddle, no libcuda, no device).
def libcuda_compute_capability
  require "fiddle"
  lib = Fiddle.dlopen("libcuda.so.1")
  fn = ->(name, args) { Fiddle::Function.new(lib[name], args, Fiddle::TYPE_INT) }
  int = Fiddle::TYPE_INT
  ptr = Fiddle::TYPE_VOIDP
  return nil unless fn.call("cuInit", [Fiddle::TYPE_UINT]).call(0).zero?
  dev = Fiddle::Pointer.malloc(4, Fiddle::RUBY_FREE)
  return nil unless fn.call("cuDeviceGet", [ptr, int]).call(dev, 0).zero?
  d = dev[0, 4].unpack1("l")
  attr = fn.call("cuDeviceGetAttribute", [ptr, int, int])
  out = Fiddle::Pointer.malloc(4, Fiddle::RUBY_FREE)
  return nil unless attr.call(out, 75, d).zero?
  major = out[0, 4].unpack1("l")
  return nil unless attr.call(out, 76, d).zero?
  [major, out[0, 4].unpack1("l")]
rescue LoadError, StandardError
  nil
end
