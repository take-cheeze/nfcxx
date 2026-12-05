# nfcxx-cuda-sm.rb: the SM device code is built for when NFCXX_SM is unset (scripts/nfcxx-cuda-device.rb, nfcxx-cuda-live.rb,
# cuda-cub.rb). docs/notes/gpu.md, "Device image".

# NFCXX_SM unset when the driver runs a plan: the SM of the machine's first GPU, from nvidia-smi's compute capability, as
# nvcc's -arch=native (8.6 -> 86; 9.0 and later get the arch-specific target, 12.0 -> 120a, which llama.cpp's Blackwell
# MMA needs), so that what is built runs on the machine that built it. nil (the default, 75) without a GPU or with
# NFCXX_SM_DETECT=0. Asked once per process.
def detected_sm(env)
  return nil unless env.fetch("NFCXX_SM", "").empty? && env["NFCXX_SM_DETECT"] != "0"
  return $nfcxx_detected_sm if defined?($nfcxx_detected_sm)
  out = begin
    IO.popen(["nvidia-smi", "--query-gpu=compute_cap", "--format=csv,noheader"], err: File::NULL, &:read)
  rescue SystemCallError
    nil
  end
  m = out&.lines&.first&.match(/\A\s*(\d+)\.(\d)\s*\z/)
  $nfcxx_detected_sm = m && "#{m[1]}#{m[2]}#{m[1].to_i >= 9 ? "a" : ""}"
end
