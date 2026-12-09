"""Check the Metis tile pipeline without an SDK; set METIS_TEST=1 for hardware."""

from collections import deque
import os
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest

import numpy as np

from conv_metis import MetisConvSchedule, _run_tiles
from conv_schedule import Conv
from test_conv_schedule import reference


class DelayedIdentity:
    def __init__(self, delay):
        self.pending = deque([None] * delay)
        self.submissions = 0

    def run(self, inputs, outputs):
        padded, = inputs
        self.pending.append(padded[:, :, :, 1:3].copy())
        result = self.pending.popleft()
        outputs[0].fill(127)
        if result is not None:
            outputs[0][:, :, :, :2] = result - 12
        padded.fill(127)
        self.submissions += 1


class MetisConvScheduleTest(unittest.TestCase):
    def test_dma_warmup_and_drain(self):
        x = np.arange(2 * 2 * 11, dtype=np.float16).reshape(2, 2, 11)
        conv = Conv(np.eye(2, dtype=np.float16).reshape(2, 2, 1, 1), np.zeros(2, np.float16))
        with TemporaryDirectory() as work:
            schedule = MetisConvSchedule(x.shape, [conv], model_dir=work, tile_shape=(2, 2))
            for delay in (0, 2):
                output = np.full_like(x, -1)
                for tiles in schedule.groups.values():
                    h, w = tiles[0].signature[0]
                    input_info = SimpleNamespace(
                        shape=(1, h, w, 4), unpadded_shape=(1, h, w, 2), dtype=np.int8,
                        padding=[(0, 0)] * 3 + [(1, 1)], scale=1, zero_point=7,
                    )
                    output_info = SimpleNamespace(
                        shape=(1, h, w, 4), unpadded_shape=(1, h, w, 2), dtype=np.int8,
                        padding=[(0, 0)] * 3 + [(0, 2)], scale=1, zero_point=-5,
                    )
                    instance = DelayedIdentity(delay)
                    _run_tiles(instance, tiles, x, output, input_info, output_info, delay)
                    self.assertEqual(instance.submissions, len(tiles) + delay)
                np.testing.assert_array_equal(output, x)

    def test_calibration_crops_use_full_input_halos(self):
        x = np.arange(3 * 8 * 13, dtype=np.float16).reshape(3, 8, 13)
        w = np.ones((3, 3, 3, 3), dtype=np.float16)
        conv = Conv(w, np.zeros(3, np.float16), padding=(1, 1, 1, 1), relu=True)
        with TemporaryDirectory() as work:
            schedule = MetisConvSchedule(x.shape, [conv, conv], model_dir=work, tile_shape=(3, 4))
            for tiles in schedule.groups.values():
                samples = list(schedule._calibration_tiles(lambda: iter([x]), tiles))
                self.assertEqual(len(samples), len(tiles))
                for tile, sample in zip(tiles, samples):
                    top, left, bottom, right = tile.source
                    self.assertEqual(sample.dtype, np.float32)
                    self.assertTrue(sample.flags.c_contiguous)
                    np.testing.assert_array_equal(sample[0], x[:, top:bottom, left:right])

    @unittest.skipUnless(os.environ.get("METIS_TEST") == "1", "requires Voyager and a Metis device")
    def test_metis_hardware(self):
        rng = np.random.default_rng(34)
        x = rng.uniform(-1, 1, (8, 12, 36)).astype(np.float16)
        w = (np.eye(8, dtype=np.float16)[:, :, None, None]
             * np.full((1, 1, 3, 3), 0.125, dtype=np.float16))
        b = np.zeros(8, dtype=np.float16)
        layers = [Conv(w, b, relu=True), Conv(w, b)]
        with TemporaryDirectory() as work:
            schedule = MetisConvSchedule(x.shape, layers, model_dir=work, tile_shape=(8, 8))
            calibration = [rng.uniform(-1, 1, x.shape).astype(np.float32) for _ in range(8)]
            schedule.compile(lambda: iter(calibration))
            buffered = schedule.run(x)
            schedule.double_buffer = False
            np.testing.assert_array_equal(buffered, schedule.run(x))
            np.testing.assert_allclose(buffered, reference(x, layers), atol=0.04, rtol=0.05)
