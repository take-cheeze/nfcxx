"""Exercise the ONNX tile path. Set QNN_TEST=1 to use Qualcomm HTP."""

import os
import unittest

import numpy as np

from conv_ort import OrtConvSchedule
from conv_schedule import Conv
from test_conv_schedule import reference


class OrtConvScheduleTest(unittest.TestCase):
    def test_halos_and_tails(self):
        provider = "CPUExecutionProvider"
        kwargs = {}
        if os.environ.get("QNN_TEST") == "1":
            import onnxruntime as ort
            import onnxruntime_qnn as qnn

            provider = "QNNExecutionProvider"
            ort.register_execution_provider_library(provider, qnn.get_library_path())
            kwargs["ep_device"] = next(d for d in ort.get_ep_devices()
                                       if d.ep_name == provider and d.device.type == ort.OrtHardwareDeviceType.NPU)
            kwargs["provider_options"] = {"backend_path": qnn.get_qnn_htp_path()}

        rng = np.random.default_rng(42)
        x = rng.integers(-2, 3, (2, 7, 13)).astype(np.float16)
        w = rng.integers(-1, 2, (2, 2, 3, 3)).astype(np.float16)
        b = rng.integers(-2, 3, 2).astype(np.float16)
        chain = [Conv(w, b, stride=(2, 1), padding=(1, 1, 2, 0), relu=True), Conv(w, b)]
        schedule = OrtConvSchedule(x.shape, chain, tile_shape=(2, 4), provider=provider, **kwargs)
        np.testing.assert_array_equal(schedule.run(x), reference(x, chain))
