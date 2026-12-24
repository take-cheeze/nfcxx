# The ONNX model zoo's MobileNetV2 for scripts/onnx-nvdla.rb and tests/veryl/litex/run.sh.
#   mobilenet.py mobilenetv2-12.onnx imagenette.parquet COUNT OUTDIR [LEAST]
# The first is from https://github.com/onnx/models (validated/vision/classification/mobilenet), the second the validation part of Imagenette, ten
# classes of ImageNet, from https://huggingface.co/datasets/frgfm/imagenette (320px). Writes model.onnx, which
# onnxsim quantized to int8 with 100 of its images, and of COUNT others (3825 at most) inputs.bin,
# labels.bin (of ImageNet's 1000, 16 bits each) and reference.bin, what onnxruntime answers. With LEAST its 1x1 layers of
# that many weights or more, all with 0, have weights of 4 bits (quantize.py's int4). Needs onnx, onnxruntime, onnxsim,
# pillow and pyarrow.
import io
import os
import subprocess
import sys

import numpy as np
import onnx
import pyarrow.parquet
from PIL import Image
from quantize import int4, quantize

CLASSES = np.array([0, 217, 482, 491, 497, 566, 569, 571, 574, 701], np.uint16)
model, data, count, out = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4]
os.makedirs(out, exist_ok=True)
rows = pyarrow.parquet.read_table(data).to_pylist()
rows = [rows[i] for i in np.random.default_rng(1).permutation(len(rows))]
rows, calibration = rows[:-100][:count], rows[-100:]
count = len(rows)


def pixels(file): # as the zoo says: the shorter side 256, the middle 224x224, ImageNet's mean and deviation
    image = Image.open(io.BytesIO(file)).convert("RGB")
    w, h = image.size
    scale = 256 / min(w, h)
    w, h = round(w * scale), round(h * scale)
    image = image.resize((w, h), Image.BILINEAR).crop(((w - 224) // 2, (h - 224) // 2, (w - 224) // 2 + 224, (h - 224) // 2 + 224))
    return ((np.asarray(image, np.float32) / 255 - [0.485, 0.456, 0.406]) / [0.229, 0.224, 0.225]).astype(np.float32).transpose(2, 0, 1)


images = np.stack([pixels(row["image"]["bytes"]) for row in rows])
calibration = np.stack([pixels(row["image"]["bytes"]) for row in calibration])
quantized = quantize(onnx.load(model), calibration)
if len(sys.argv) > 5:
    int4(onnx.load(model), quantized, calibration, int(sys.argv[5]))
onnx.save(quantized, f"{out}/model.onnx")
labels = CLASSES[[row["label"] for row in rows]]
labels.tofile(f"{out}/labels.bin")
np.save(f"{out}/images.npy", images)
subprocess.run([sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), "onnx_models.py"), "run", f"{out}/model.onnx", f"{out}/images.npy", out],
               check=True)
os.remove(f"{out}/images.npy")
answers = np.fromfile(f"{out}/reference.bin", np.int8).reshape(count, -1)
print(f"{(answers.argmax(1) == labels).sum()} of {count} right in onnxruntime")
