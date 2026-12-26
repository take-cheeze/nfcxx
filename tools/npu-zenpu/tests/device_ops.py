#!/usr/bin/env python3
"""Every operator ov_ir.py writes, alone on the NPU against onnxruntime: python device_ops.py [NAME...] (hold npu_lock).

A build that aborts the driver's compiler takes the process along, so each runs in one of its own."""
import os
import subprocess
import sys

import numpy as np
from onnx import TensorProto as T
from onnx import helper as h
from onnx import numpy_helper

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
RNG = np.random.default_rng(0)
MAP, ROWS = (1, 8, 14, 14), (1, 32, 24)


def f32(*shape):
    return RNG.normal(size=shape).astype(np.float32)


# name: (operator, attributes, constant inputs, shape of the input)
CASES = {
    "maxpool": ("MaxPool", dict(kernel_shape=[3, 3], strides=[2, 2], pads=[1] * 4), [], MAP),
    "maxpool_ceil": ("MaxPool", dict(kernel_shape=[3, 3], strides=[2, 2], ceil_mode=1), [], MAP),
    "avgpool": ("AveragePool", dict(kernel_shape=[2, 2], strides=[2, 2]), [], MAP),
    "avgpool_pad": ("AveragePool", dict(kernel_shape=[3, 3], strides=[2, 2], pads=[1] * 4), [], MAP),
    "avgpool_pad_counted": ("AveragePool", dict(kernel_shape=[3, 3], pads=[1] * 4, count_include_pad=1), [], MAP),
    "conv_same_upper": ("Conv", dict(strides=[2, 2], auto_pad="SAME_UPPER"), [f32(16, 8, 3, 3)], MAP),
    "conv_same_lower": ("Conv", dict(strides=[2, 2], auto_pad="SAME_LOWER"), [f32(16, 8, 3, 3)], MAP),
    "conv_dilated": ("Conv", dict(dilations=[2, 2], pads=[2] * 4), [f32(16, 8, 3, 3), f32(16)], MAP),
    "conv_groups": ("Conv", dict(group=4, pads=[1] * 4), [f32(16, 2, 3, 3), f32(16)], MAP),
    "conv_1d": ("Conv", dict(pads=[1, 1]), [f32(16, 32, 3), f32(16)], ROWS),
    "deconv": ("ConvTranspose", dict(strides=[2, 2]), [f32(8, 6, 2, 2), f32(6)], MAP),
    "deconv_output_padding": ("ConvTranspose", dict(strides=[2, 2], pads=[1] * 4, output_padding=[1, 1]), [f32(8, 6, 3, 3)], MAP),
    "deconv_groups": ("ConvTranspose", dict(strides=[2, 2], group=8), [f32(8, 1, 2, 2)], MAP),
    "batchnorm": ("BatchNormalization", {}, [f32(8), f32(8), f32(8), np.abs(f32(8)) + 0.1], MAP),
    "global_average": ("GlobalAveragePool", {}, [], MAP),
    "global_max": ("GlobalMaxPool", {}, [], MAP),
    "flatten": ("Flatten", {}, [], MAP),
    "gemm": ("Gemm", dict(transB=1, alpha=0.5, beta=2.0), [f32(10, 24), f32(10)], (5, 24)),
    "gemm_transA": ("Gemm", dict(transA=1), [f32(5, 10), f32(10)], (5, 24)),
    "expand": ("Expand", {}, [np.int64([1, 8, 14, 14])], (1, 8, 1, 14)),
    "hardswish": ("HardSwish", {}, [], MAP),
    "hardsigmoid": ("HardSigmoid", dict(alpha=1 / 6), [], MAP),
    "leaky_relu": ("LeakyRelu", dict(alpha=0.1), [], MAP),
    "prelu": ("PRelu", {}, [np.abs(f32(8, 1, 1)) / 4], MAP),
    "prelu_4d": ("PRelu", {}, [np.abs(f32(1, 8, 1, 1)) / 4], MAP),
    "elu": ("Elu", dict(alpha=0.7), [], MAP),
    "softplus": ("Softplus", {}, [], MAP),
    "mish": ("Mish", {}, [], MAP),
    "gelu": ("Gelu", {}, [], MAP),
    "clip": ("Clip", {}, [np.float32(-0.5), np.float32(1)], MAP),
    "pad": ("Pad", {}, [np.int64([0, 0, 1, 2, 0, 0, 3, 0]), np.float32(1.5)], MAP),
    "pad_reflect": ("Pad", dict(mode="reflect"), [np.int64([0, 0, 1, 2, 0, 0, 3, 1])], MAP),
    "resize_nearest": ("Resize", dict(mode="nearest", coordinate_transformation_mode="asymmetric", nearest_mode="floor"),
                       [None, np.float32([1, 1, 2, 2])], MAP),
    "resize_linear": ("Resize", dict(mode="linear"), [None, np.float32([1, 1, 2, 2])], MAP),
    "resize_linear_sizes": ("Resize", dict(mode="linear", coordinate_transformation_mode="align_corners"),
                            [None, None, np.int64([1, 8, 20, 27])], MAP),
    "resize_linear_down": ("Resize", dict(mode="linear"), [None, None, np.int64([1, 8, 9, 7])], MAP),
    "resize_nearest_sizes": ("Resize", dict(mode="nearest"), [None, None, np.int64([1, 8, 20, 9])], MAP),
    "resize_nearest_scales": ("Resize", dict(mode="nearest", nearest_mode="floor", coordinate_transformation_mode="asymmetric"),
                              [None, np.float32([1, 1, 1.5, 0.7])], MAP),
    "resize_cubic": ("Resize", dict(mode="cubic", cubic_coeff_a=-0.75), [None, np.float32([1, 1, 2, 1.5])], MAP),
    "depth_to_space": ("DepthToSpace", dict(blocksize=2), [], MAP),
    "depth_to_space_crd": ("DepthToSpace", dict(blocksize=2, mode="CRD"), [], MAP),
    "space_to_depth": ("SpaceToDepth", dict(blocksize=2), [], MAP),
    "reduce_max": ("ReduceMax", {}, [np.int64([1])], MAP),
    "reduce_min": ("ReduceMin", dict(keepdims=0), [np.int64([2, 3])], MAP),
    "reduce_l1": ("ReduceL1", {}, [np.int64([1])], MAP),
    "reduce_l2": ("ReduceL2", {}, [np.int64([2, 3])], MAP),
    "layernorm": ("LayerNormalization", dict(axis=-1), [f32(24), f32(24)], ROWS),
    "softmax": ("Softmax", dict(axis=-1), [], ROWS),
    "sin": ("Sin", {}, [], MAP),
    "cos": ("Cos", {}, [], MAP),
    "slice": ("Slice", {}, [np.int64([1, 2]), np.int64([7, 12]), np.int64([1, 2]), np.int64([2, 3])], MAP),
    "tan": ("Tan", {}, [], MAP, "unit"),
    "atan": ("Atan", {}, [], MAP),
    "sinh": ("Sinh", {}, [], MAP),
    "cosh": ("Cosh", {}, [], MAP),
    "asinh": ("Asinh", {}, [], MAP),
    "asin": ("Asin", {}, [], MAP, "unit"),
    "acos": ("Acos", {}, [], MAP, "unit"),
    "atanh": ("Atanh", {}, [], MAP, "unit"),
    "acosh": ("Acosh", {}, [], MAP, "above1"),
    "sign": ("Sign", {}, [], MAP),
    "round": ("Round", {}, [], MAP, "eighths"),
    "fmod": ("Mod", dict(fmod=1), [np.float32(0.75)], MAP, "eighths"),
    "cumsum": ("CumSum", {}, [np.int64(1)], ROWS),
    "cumsum_reverse": ("CumSum", dict(exclusive=1, reverse=1), [np.int64(2)], ROWS),
    "gather_elements": ("GatherElements", dict(axis=2), [RNG.integers(0, 24, (1, 32, 5))], ROWS),
    "gather_nd": ("GatherND", {}, [np.int64([[0, 3], [0, 31], [0, 7]])], ROWS),
    "scatter_nd": ("ScatterND", {}, [np.int64([[0, 3], [0, 31]]), f32(2, 24)], ROWS),
    "scatter_elements": ("ScatterElements", dict(axis=1), [RNG.permutation(32)[:4].reshape(1, 4, 1).repeat(24, 2),
                                                           f32(1, 4, 24)], ROWS),
    "scatter_elements_add": ("ScatterElements", dict(axis=1, reduction="add"), [
        RNG.permutation(32)[:4].reshape(1, 4, 1).repeat(24, 2), f32(1, 4, 24)], ROWS),
    "tile": ("Tile", {}, [np.int64([1, 2, 3])], ROWS),
    "argmax": ("ArgMax", dict(axis=1, keepdims=0), [], MAP, "ranks"),
    "argmin": ("ArgMin", dict(axis=-1), [], ROWS, "ranks"),
    "lrn": ("LRN", dict(size=5, alpha=0.1, beta=0.75, bias=1.0), [], MAP),
    "lrn_large": ("LRN", dict(size=5, alpha=1e-4), [], MAP, "thousands"),
    "instance_norm": ("InstanceNormalization", {}, [f32(8), f32(8)], MAP),
    "grid_sample": ("GridSample", {}, [np.clip(f32(1, 9, 11, 2) / 2, -1.2, 1.2)], MAP),
    "roi_align": ("RoiAlign", dict(output_height=3, output_width=3, sampling_ratio=2, spatial_scale=0.5),
                  [np.float32([[2, 3, 20, 22], [0, 0, 9, 13]]), np.int64([0, 0])], MAP),
    "lstm": ("LSTM", dict(hidden_size=6), [f32(1, 24, 5), f32(1, 24, 6), f32(1, 48)], (7, 1, 5)),
    "lstm_both": ("LSTM", dict(hidden_size=6, direction="bidirectional"), [f32(2, 24, 5), f32(2, 24, 6), f32(2, 48)], (7, 2, 5)),
    "gru": ("GRU", dict(hidden_size=6, linear_before_reset=1), [f32(1, 18, 5), f32(1, 18, 6), f32(1, 36)], (7, 1, 5)),
    "gru_reset_after": ("GRU", dict(hidden_size=6), [f32(1, 18, 5), f32(1, 18, 6), f32(1, 36)], (7, 1, 5)),
    # what lower.py writes, or the standard's own definition
    "sum": ("Sum", {}, [f32(8, 1, 1), f32(14)], MAP),
    "mean": ("Mean", {}, [f32(8, 1, 1), f32(14)], MAP),
    "reciprocal": ("Reciprocal", {}, [], MAP, "above1"),
    "trilu": ("Trilu", dict(upper=0), [np.int64(1)], ROWS),
    "lp_normalize": ("LpNormalization", dict(axis=1), [], MAP),
    "global_lp_pool": ("GlobalLpPool", {}, [], MAP),
    "lp_pool": ("LpPool", dict(kernel_shape=[2, 2], strides=[2, 2]), [], MAP),
    "hardmax": ("Hardmax", dict(axis=1), [], MAP, "ranks"),
    "stft": ("STFT", {}, [np.int64(16), np.hanning(64).astype(np.float32)], (1, 400, 1)),
    "dft": ("DFT", dict(onesided=1), [None, np.int64(1)], (1, 40, 1)),
    "dft_complex": ("DFT", dict(inverse=1), [None, np.int64(1)], (1, 40, 2)),
    "maxpool_dilated": ("MaxPool", dict(kernel_shape=[3, 3], dilations=[2, 2]), [], MAP),
    "avgpool_dilated": ("AveragePool", dict(kernel_shape=[3, 3], dilations=[2, 2], pads=[1] * 4), [], MAP),
    "avgpool_ceil": ("AveragePool", dict(kernel_shape=[3, 3], strides=[2, 2], ceil_mode=1), [], MAP),
    "avgpool_ceil_pad": ("AveragePool", dict(kernel_shape=[3, 3], strides=[2, 2], pads=[1, 1, 0, 0], ceil_mode=1), [], MAP),
    "deconv_same": ("ConvTranspose", dict(strides=[2, 2], auto_pad="SAME_UPPER"), [f32(8, 6, 3, 3)], MAP),
    "resize_crop": ("Resize", dict(mode="linear", coordinate_transformation_mode="tf_crop_and_resize", extrapolation_value=2.0),
                    [np.float32([0, 0, 0.2, 0.1, 1, 1, 1.2, 0.9]), None, np.int64([1, 8, 10, 9])], MAP),
    "resize_axes": ("Resize", dict(mode="linear", axes=[3, 2]), [None, None, np.int64([20, 9])], MAP),
    "resize_aspect": ("Resize", dict(mode="linear", axes=[2, 3], keep_aspect_ratio_policy="not_larger"),
                      [None, None, np.int64([20, 31])], MAP),
    "resize_channels": ("Resize", dict(mode="linear"), [None, None, np.int64([1, 5, 14, 14])], MAP),
    "selu": ("Selu", {}, [], MAP),
    "celu": ("Celu", dict(alpha=0.8), [], MAP),
    "shrink": ("Shrink", dict(lambd=0.4, bias=0.1), [], MAP, "eighths"),
    "softsign": ("Softsign", {}, [], MAP),
    "thresholded_relu": ("ThresholdedRelu", dict(alpha=0.3), [], MAP, "eighths"),
    "log_softmax": ("LogSoftmax", dict(axis=-1), [], ROWS),
    "group_norm": ("GroupNormalization", dict(num_groups=4), [f32(4), f32(4)], MAP),
    "variance_norm": ("MeanVarianceNormalization", {}, [], MAP),
    "reduce_log_sum_exp": ("ReduceLogSumExp", {}, [np.int64([1])], MAP),
    "reduce_sum_square": ("ReduceSumSquare", {}, [np.int64([1])], MAP),
    "center_crop_pad": ("CenterCropPad", dict(axes=[2, 3]), [np.int64([10, 18])], MAP),
    "einsum": ("Einsum", dict(equation="bhqd,bkhd->bhqk"), [f32(1, 9, 8, 14)], MAP),
    "rms_norm_fused": ("SimplifiedLayerNormalization", dict(axis=-1, epsilon=1e-5), [f32(576)], (1, 32, 576), "hidden"),
    "einsum_trace": ("Einsum", dict(equation="abcd,cde->bea"), [f32(14, 14, 5)], MAP),
}
# of the input, where the operator has a domain or a weak spot
RANGE = {"hidden": lambda x: x * np.geomspace(0.02, 1500, x.shape[1], dtype=np.float32)[:, None],
         "unit": np.tanh, "thousands": lambda x: 1000 * x, "above1": lambda x: np.abs(x) + 1,
         "eighths": lambda x: np.rint(x * 8) / 8,  # exact in fp16, for functions that jump
         "ranks": lambda x: x.reshape(-1).argsort().argsort().reshape(x.shape).astype(np.float32)}


def model(name):
    op, attrs, consts, shape, *domain = CASES[name]
    ins = ["x"] + ["" if c is None else "c%d" % k for k, c in enumerate(consts)]
    g = h.make_graph([h.make_node(op, ins, ["y"], **attrs)], name, [h.make_tensor_value_info("x", T.FLOAT, shape)],
                     [h.make_tensor_value_info("y", T.INT64 if op.startswith("Arg") else T.FLOAT, None)],
                     [numpy_helper.from_array(np.asarray(c), "c%d" % k) for k, c in enumerate(consts) if c is not None])
    m = h.make_model(g, opset_imports=[h.make_opsetid("", 20)])
    m.ir_version = 9
    x = f32(*shape)
    return m, RANGE[domain[0]](x) if domain else x


def one(name):
    import onnxruntime as ort

    import zenpu
    m, x = model(name)
    ref = ort.InferenceSession(m.SerializeToString(), providers=["CPUExecutionProvider"]).run(None, {"x": x})[0]
    y = next(iter(zenpu.compile_onnx(m)({"x": x}).values()))
    if y.size != ref.size:
        raise SystemExit("FAIL %s values for %s" % (y.shape, ref.shape))
    e = float(np.abs(y.reshape(ref.shape) - ref).max() / max(np.abs(ref).max(), 1e-6))
    print("%s error %.4f" % ("ok  " if e < 0.02 else "FAIL", e))


if __name__ == "__main__":
    if sys.argv[1:2] == ["--one"]:
        one(sys.argv[2])
        sys.exit()
    bad = 0
    for name in sys.argv[1:] or CASES:
        p = subprocess.run([sys.executable, __file__, "--one", name], capture_output=True, text=True, timeout=120)
        line = p.stdout.strip().splitlines()[-1:] if p.returncode == 0 else ["FAIL " + " ".join(p.stderr.split())[-300:]]
        bad += not line or not line[0].startswith("ok")
        print("%-24s %s" % (name, line[0] if line else "FAIL no output"), flush=True)
    sys.exit(bad > 0)
