"""Minimal direct-XRT runner: one xclbin / hardware context, several instruction streams (one per runtime sequence)."""
import os
from pathlib import Path
import numpy as np
import pyxrt


class Buf:
    def __init__(self, rt, nbytes, group, dtype):
        self.bo = pyxrt.bo(rt.device, int(nbytes), pyxrt.bo.host_only, group)
        self.a = np.frombuffer(self.bo.map(), dtype=dtype)

    def to_dev(self):
        self.bo.sync(pyxrt.xclBOSyncDirection.XCL_BO_SYNC_BO_TO_DEVICE)

    def from_dev(self):
        self.bo.sync(pyxrt.xclBOSyncDirection.XCL_BO_SYNC_BO_FROM_DEVICE)


class Runner:
    def __init__(self, xclbin, kernel_name="MLIR_AIE"):
        self.device = pyxrt.device(0)
        self.xclbin = pyxrt.xclbin(str(xclbin))
        uuid = self.device.register_xclbin(self.xclbin)
        qos = os.environ.get("XDNA_QOS")  # e.g. "gops=1000000,fps=1000": QoS hints the driver uses to pick clocks
        if qos:
            cfg = {k: int(v) for k, v in (kv.split("=") for kv in qos.split(","))}
            self.ctx = pyxrt.hw_context(self.device, uuid, cfg)
        else:
            self.ctx = pyxrt.hw_context(self.device, uuid)
        self.kernel = pyxrt.kernel(self.ctx, kernel_name)
        self.insts = {}
        self.runs = {}

    def add_insts(self, name, path):
        data = Path(path).read_bytes()
        bo = pyxrt.bo(self.device, len(data), pyxrt.bo.cacheable, self.kernel.group_id(1))
        bo.write(data, 0)
        bo.sync(pyxrt.xclBOSyncDirection.XCL_BO_SYNC_BO_TO_DEVICE)
        self.insts[name] = (bo, len(data))

    def buf(self, arg, nbytes, dtype=np.uint8):
        return Buf(self, nbytes, self.kernel.group_id(3 + arg), dtype)

    def start(self, name, *bufs):
        """submit; run objects are cached per (stream, buffers) and restarted (building one costs ~0.1 ms)"""
        key = (name,) + tuple(id(b) for b in bufs)
        r = self.runs.get(key)
        if r is None:
            bo, n = self.insts[name]
            r = pyxrt.run(self.kernel)
            for i, v in enumerate((3, bo, n) + tuple(b.bo for b in bufs)):
                r.set_arg(i, v)
            self.runs[key] = r
        r.start()
        return r

    def run(self, name, *bufs):
        r = self.start(name, *bufs)
        st = r.wait(60000)
        if st != pyxrt.ert_cmd_state.ERT_CMD_STATE_COMPLETED:
            raise RuntimeError(f"{name}: {st}")
