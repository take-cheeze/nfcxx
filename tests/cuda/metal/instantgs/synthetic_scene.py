"""A small COLMAP scene for InstantGS: coloured spheres seen from a ring of cameras. usage: synthetic_scene.py DIR

The images are the points drawn as discs, nearest last, so a trained model should reach a PSNR well above the one of a
blank image. Nothing is downloaded.
"""
import os
import struct
import sys
import numpy as np
from PIL import Image

WIDTH, HEIGHT, FOCAL, CAMERAS, POINTS = 400, 300, 350.0, 32, 12000


def quaternion(r):
    w = np.sqrt(max(0.0, 1.0 + r[0, 0] + r[1, 1] + r[2, 2])) / 2
    x = np.sqrt(max(0.0, 1.0 + r[0, 0] - r[1, 1] - r[2, 2])) / 2
    y = np.sqrt(max(0.0, 1.0 - r[0, 0] + r[1, 1] - r[2, 2])) / 2
    z = np.sqrt(max(0.0, 1.0 - r[0, 0] - r[1, 1] + r[2, 2])) / 2
    return w, np.copysign(x, r[2, 1] - r[1, 2]), np.copysign(y, r[0, 2] - r[2, 0]), np.copysign(z, r[1, 0] - r[0, 1])


def main(out):
    rng = np.random.default_rng(0)
    centers = np.array([[0, 0, 0], [1.6, 0.2, 0.3], [-1.3, -0.3, 0.9], [0.2, 0.5, -1.7]])
    radii = np.array([0.9, 0.5, 0.6, 0.45])
    base = np.array([[220, 60, 50], [60, 190, 80], [60, 90, 220], [230, 200, 60]], dtype=np.float64)
    which = rng.integers(0, len(centers), POINTS)
    normals = rng.normal(size=(POINTS, 3))
    normals /= np.linalg.norm(normals, axis=1, keepdims=True)
    xyz = centers[which] + normals * radii[which, None]
    shade = 0.55 + 0.45 * np.clip(normals @ np.array([0.4, -0.8, 0.45]), -1, 1)
    stripes = 0.8 + 0.2 * np.sign(np.sin(normals[:, 1] * 9.0))
    rgb = np.clip(base[which] * (shade * stripes)[:, None], 0, 255).astype(np.uint8)

    sparse, images = os.path.join(out, "sparse", "0"), os.path.join(out, "images")
    os.makedirs(sparse, exist_ok=True)
    os.makedirs(images, exist_ok=True)
    with open(os.path.join(sparse, "cameras.bin"), "wb") as f:
        f.write(struct.pack("<Q", 1) + struct.pack("<iiQQ", 1, 1, WIDTH, HEIGHT))
        f.write(struct.pack("<4d", FOCAL, FOCAL, WIDTH / 2, HEIGHT / 2))
    with open(os.path.join(sparse, "points3D.bin"), "wb") as f:
        f.write(struct.pack("<Q", POINTS))
        for i in range(POINTS):
            f.write(struct.pack("<Q3d3BdQ", i + 1, *xyz[i], *rgb[i], 0.5, 0))
    with open(os.path.join(sparse, "images.bin"), "wb") as f:
        f.write(struct.pack("<Q", CAMERAS))
        for k in range(CAMERAS):
            angle = 2 * np.pi * k / CAMERAS
            position = np.array([5.2 * np.cos(angle), -0.9 + 0.7 * np.sin(3 * angle), 5.2 * np.sin(angle)])
            forward = -position / np.linalg.norm(position)
            right = np.cross(forward, [0.0, 1.0, 0.0])
            right /= np.linalg.norm(right)
            rotation = np.stack([right, np.cross(forward, right), forward])
            translation = -rotation @ position
            name = f"view_{k:03d}.png"
            f.write(struct.pack("<i7di", k + 1, *quaternion(rotation), *translation, 1) + name.encode() + b"\0")
            f.write(struct.pack("<Q", 0))

            cam = xyz @ rotation.T + translation
            u = np.round(FOCAL * cam[:, 0] / cam[:, 2] + WIDTH / 2).astype(int)
            v = np.round(FOCAL * cam[:, 1] / cam[:, 2] + HEIGHT / 2).astype(int)
            picture = np.full((HEIGHT, WIDTH, 3), 0, np.uint8)
            for i in np.argsort(-cam[:, 2]):
                size = max(2, int(round(FOCAL * 0.035 / cam[i, 2])))
                picture[max(0, v[i] - size):max(0, v[i] + size + 1), max(0, u[i] - size):max(0, u[i] + size + 1)] = rgb[i]
            Image.fromarray(picture).save(os.path.join(images, name))


if __name__ == "__main__":
    main(sys.argv[1])
