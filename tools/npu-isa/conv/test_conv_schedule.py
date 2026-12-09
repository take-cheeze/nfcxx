"""Run with python -m unittest test_conv_schedule from this directory."""

import os
import unittest

import numpy as np

from conv_schedule import Conv, ConvSchedule


def reference(x, layers):
    for layer in layers:
        top, left, bottom, right = layer.padding
        kh, kw = layer.weights.shape[2:]
        sh, sw = layer.stride
        padded = np.pad(x.astype(np.float32), ((0, 0), (top, bottom), (left, right)))
        windows = np.lib.stride_tricks.sliding_window_view(padded, (kh, kw), axis=(1, 2))
        x = np.einsum("chwkl,ockl->ohw", windows[:, ::sh, ::sw], layer.weights)
        x += layer.bias[:, None, None]
        if layer.relu:
            x = np.maximum(x, 0)
        x = x.astype(np.float16)
    return x


class ConvScheduleTest(unittest.TestCase):
    def setUp(self):
        rng = np.random.default_rng(42)
        self.x = rng.integers(-2, 3, (2, 13, 19)).astype(np.float16)

        def layer(shape, stride, pads, relu=False):
            return Conv(rng.integers(-1, 2, shape).astype(np.float16),
                        rng.integers(-2, 3, shape[0]).astype(np.float16), stride, pads, relu)

        self.layers = (
            layer((3, 2, 3, 2), (2, 1), (1, 0, 2, 1), True),
            layer((2, 3, 2, 3), (1, 2), (0, 2, 1, 0)),
        )
        self.device = os.environ.get("NPU_TEST_DEVICE", "CPU")

    def test_tunnel_halos_and_tails(self):
        for requests in (1, 2):
            with self.subTest(requests=requests):
                schedule = ConvSchedule(self.x.shape, self.layers, tile_shape=(3, 2),
                                        requests=requests, device=self.device)
                self.assertTrue(any(len(group) > 1 for group in schedule.groups.values()))
                for x in (self.x, self.x[:, :, ::-1]):
                    np.testing.assert_array_equal(schedule.run(x), reference(x, self.layers))

    def test_tile_budget(self):
        schedule = ConvSchedule(self.x.shape, self.layers, tile_bytes=1300, device=self.device)
        self.assertLessEqual(schedule.tile_bytes, 1300)
        self.assertGreater(sum(map(len, schedule.groups.values())), 1)
        np.testing.assert_array_equal(schedule.run(self.x), reference(self.x, self.layers))
        with self.assertRaisesRegex(ValueError, "one output pixel"):
            ConvSchedule(self.x.shape, self.layers, tile_bytes=1, device=self.device)
