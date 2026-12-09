"""Set XDNA_TEST=1 to verify tiled convolution chains on an AMD NPU."""

import os
import unittest

import numpy as np

from conv_schedule import Conv, _ConvSchedule
from conv_xdna import XdnaConvSchedule
from test_conv_schedule import reference


class XdnaFootprintTest(unittest.TestCase):
    def test_only_io_is_double_buffered(self):
        w = np.empty((8, 8, 3, 3), dtype=np.float16)
        b = np.empty(8, dtype=np.float16)
        schedule = _ConvSchedule((8, 12, 36), [Conv(w, b), Conv(w, b)], tile_shape=(8, 8),
                                 tile_bytes=28 * 1024, requests=2, storage_bytes=4, io_slots=2)
        self.assertEqual(schedule.tile_shape, (8, 8))
        # Two 12x12 inputs and 8x8 outputs, one 10x10 intermediate and one parameter set.
        expected = 4 * (2 * 8 * (12 * 12 + 8 * 8) + 8 * 10 * 10 + 2 * (w.size + b.size))
        self.assertEqual(schedule.tile_bytes, expected)


@unittest.skipUnless(os.environ.get("XDNA_TEST") == "1", "requires an AMD NPU and IRON")
class XdnaConvScheduleTest(unittest.TestCase):
    def test_streamed_chain(self):
        rng = np.random.default_rng(17)
        x = rng.integers(-2, 3, (2, 8, 16)).astype(np.float16)
        w = rng.integers(-1, 2, (2, 2, 3, 3)).astype(np.float16)
        b = rng.integers(-2, 3, 2).astype(np.float16)
        chain = [Conv(w, b, relu=True), Conv(w, b)]
        for requests in (1, 2):
            with self.subTest(requests=requests):
                schedule = XdnaConvSchedule(x.shape, chain, tile_shape=(4, 4), requests=requests)
                self.assertEqual([len(tiles) for tiles in schedule.groups.values()], [3])
                np.testing.assert_array_equal(schedule.run(x), reference(x, chain))

    def test_tiled_boundaries(self):
        rng = np.random.default_rng(29)
        x = rng.integers(-2, 3, (2, 7, 9)).astype(np.float16)
        w = rng.integers(-1, 2, (2, 2, 3, 2)).astype(np.float16)
        b = rng.integers(-2, 3, 2).astype(np.float16)
        chain = [Conv(w, b, stride=(2, 1), padding=(1, 1, 2, 0), relu=True), Conv(w, b)]
        schedule = XdnaConvSchedule(x.shape, chain, tile_shape=(2, 3))
        self.assertGreater(len(schedule.groups), 1)
        np.testing.assert_array_equal(schedule.run(x), reference(x, chain))

    def test_layouts_and_host_conversion(self):
        rng = np.random.default_rng(31)
        x = rng.integers(-2, 3, (3, 7, 9)).astype(np.float16)[:, :, ::-1]
        w1 = rng.integers(-1, 2, (5, 3, 3, 2)).astype(np.float16)
        w2 = rng.integers(-1, 2, (2, 5, 2, 1)).astype(np.float16)
        chain = [
            Conv(w1, np.arange(5, dtype=np.float16), stride=(2, 1), padding=(0, 1, 1, 0), relu=True),
            Conv(w2, np.zeros(2, dtype=np.float16)),
        ]
        expected = reference(x, chain)
        hwc_x = np.ascontiguousarray(x.transpose(1, 2, 0))
        for host, layout in (("chw", "hwc"), ("hwc", "auto"), ("hwc", "chw")):
            with self.subTest(host=host, layout=layout):
                schedule = XdnaConvSchedule(x.shape, chain, tile_shape=(2, 4),
                                            layout=layout, host_layout=host)
                self.assertEqual(schedule.layout, host if layout == "auto" else layout)
                output = schedule.run(hwc_x if host == "hwc" else x)
                self.assertTrue(output.flags.c_contiguous)
                np.testing.assert_array_equal(output, expected.transpose(1, 2, 0) if host == "hwc" else expected)
