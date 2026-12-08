# A warning that numpy's C code raises names the compiled line that caused it, as CPython's frames do.
import warnings
import numpy as np


def divide():
    with warnings.catch_warnings(record=True) as w:
        warnings.simplefilter("always")
        np.float64(1.0) / np.float64(0.0)
        np.array([1.0, 2.0]) / 0.0
    return [(x.category.__name__, str(x.message), x.lineno) for x in w]


result = divide()
