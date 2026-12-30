"""InstantGS on Metal: names PyTorch's PrivateUse1 device, whose memory is nfcxx's Metal runtime's, "nfcxx".

torch_device.cpp, linked into the extension, is the device. PyTorch wants a module of the device's name too.
"""
import types
import torch


def _module():
    m = types.ModuleType("torch.nfcxx")
    m.is_available = lambda: True
    m.device_count = lambda: 1
    m.current_device = lambda: 0
    m.is_initialized = lambda: True
    m._is_in_bad_fork = lambda: False
    m.manual_seed_all = lambda seed: None
    m.manual_seed = lambda seed: None
    m.synchronize = lambda device=None: None
    return m


torch.utils.rename_privateuse1_backend("nfcxx")
torch._register_device_module("nfcxx", _module())
