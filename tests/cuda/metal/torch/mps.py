"""mps.cu's kernel on PyTorch MPS tensors. argv[1]: mps.cu built as a shared library."""
import ctypes
import sys

import torch

lib = ctypes.CDLL(sys.argv[1])
lib.nfcxx_axpy.argtypes = [ctypes.c_float, ctypes.c_void_p, ctypes.c_long, ctypes.c_void_p, ctypes.c_long, ctypes.c_int]


# the MTLBuffer of a tensor and where it starts in it, in elements (data_ptr() of the tensor itself has the offset added to
# the object's address)
def buffer(t):
    return t.untyped_storage().data_ptr(), t.storage_offset()


wrong = 0
for n, skip in ((1, 0), (1000, 3), (1 << 20, 17)):
    x = torch.arange(n + skip, device="mps", dtype=torch.float32)[skip:]
    y = torch.ones(n + 2 * skip, device="mps")[2 * skip:]
    want = y + 2 * x
    torch.mps.synchronize()
    failed = lib.nfcxx_axpy(2.0, *buffer(x), *buffer(y), n)
    wrong += failed or not torch.equal(y, want)
print(f"{'FAIL' if wrong else 'ok  '} a kernel on MPS tensors: {wrong} of 3 wrong")
sys.exit(1 if wrong else 0)
