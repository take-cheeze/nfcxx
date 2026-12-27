"""The host's side of the cache of run_joined.py against program_gen.cache_inputs (no checkpoint, no device)."""

import os
import sys

import numpy as np
import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.join(HERE, ".."), os.path.join(HERE, "..", "plamo3")]

import program_gen as pg
import run_joined as rj


@pytest.mark.parametrize("past", [992, 2016])
def test_columns_of_the_archive(past):
    sh = pg.Shape(32, past + 32, 24, 4, 128, in_place=True)
    cache = rj.Cache(sh)
    v = np.random.default_rng(past).integers(-32768, 32768, (4, past, 128)).astype("<i2")
    want = pg.cache_inputs(sh, v, v)
    assert cache.archive > 0
    some = np.arange(3, cache.archive - 5)
    for n, part in (("v_high", v >> 8), ("v_low", v)):
        flat = want[n].view(np.uint8)
        got = flat[:, cache.columns(some)]
        assert np.array_equal(got, part[:, some].swapaxes(1, 2).astype(np.uint8))
    every = cache.columns(np.arange(cache.archive))
    assert np.array_equal(np.sort(every, None), np.arange(cache.archive * 128))


def test_layers_of_16_and_32_rows_split_a_cache_alike():
    a, b = (rj.Cache(pg.Shape(n, 992 + n, 24, 4, 128, in_place=True)) for n in (16, 32))
    assert (a.archive, a.recent) == (b.archive, b.recent) == (576, 416)
    assert not a.full(16)
    a.base = 400
    assert a.full(32) and not a.full(16)
