// What lib/metal has beside the CUDA runtime API (docs/notes/cuda-metal.md).
#pragma once

// mtl_buffer: an id<MTLBuffer> of the default device, as PyTorch's untyped_storage().data_ptr() of an MPS tensor is (its storage_offset()
// elements are to be added to the address). Returns its device address for kernels, null when it is not such a buffer. The
// buffer is held until cudaFree of the address. The other API's work on it must be done before a launch
// (torch.mps.synchronize()), and the launch's before the other API reads it (cudaDeviceSynchronize()).
extern "C" void *nfcxxMetalImportBuffer(void *mtl_buffer);

// With NFCXX_METAL_PROFILE=1 in the environment: waits for the launches and writes each kernel's launches and GPU time, and the
// host's time in launches and waits, to stderr (also done at exit).
extern "C" void nfcxxMetalProfile(void);
