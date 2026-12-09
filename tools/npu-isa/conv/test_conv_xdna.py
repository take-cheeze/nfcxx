"""Set XDNA_TEST=1 to verify tiled convolution chains on an AMD NPU."""

import os
import unittest

import numpy as np

from conv_schedule import Conv
from conv_xdna import XdnaConvSchedule
from test_conv_schedule import reference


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
