import json, gzip, os, sys
S, D = sys.argv[1], sys.argv[2]
cases = json.load(open(S + "/cases.json")) + json.load(open(S + "/extra.json")) + json.load(open(S + "/transpose.json"))
order = []
def walk(v):
    if isinstance(v, dict):
        if set(v) == {"blob"}:
            if v["blob"] not in order:
                order.append(v["blob"])
        else:
            for x in v.values():
                walk(x)
    elif isinstance(v, list):
        for x in v:
            walk(x)
for c in cases:
    walk(c["args"]); walk(c["kwargs"])
blobs = {h: gzip.open(S + "/blobs/%s.bin.gz" % h).read().hex() for h in order}
doc = {"source": "onnx-simplifier scripts/axera (tiny_emit.py, mcode.py, transpose_fields.py, reducesum_decode.py)",
       "cases": cases, "blob_order": order, "blobs": blobs}
data = json.dumps(doc, separators=(",", ":")).encode()
with gzip.GzipFile(D + "/golden.json.gz", "wb", mtime=0, compresslevel=9) as f:
    f.write(data)
print(len(cases), "cases", len(order), "blobs", len(data), "->", os.path.getsize(D + "/golden.json.gz"))
