import atexit, base64, gzip, json, os, sys
sys.path.insert(0, os.path.join(os.environ["ONNXSIM"], "scripts", "axera"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import recplugin
atexit.unregister(recplugin.dump)
from recplugin import enc, res
import transpose_fields as tf
D = os.path.join(os.environ["ONNXSIM"], "scripts", "axera", "fixtures", "transpose_untiled")
idx = json.load(open(D + "/index.json"))
orc = {tuple(map(int, k.split(","))): base64.b64decode(v) for k, v in json.load(gzip.open(D + "/oracles.json.gz")).items()}
cases = []
def add(fn, args, kwargs, call):
    try:
        out = call()
    except Exception as e:
        cases.append({"module": "transpose_fields", "fn": fn, "args": enc(args), "kwargs": enc(kwargs), "error": type(e).__name__}); return
    cases.append({"module": "transpose_fields", "fn": fn, "args": enc(args), "kwargs": enc(kwargs), "result": res(out)})
for e in idx:
    t = (e["R"], e["template_C"])
    import onnx
    m = onnx.load_model_from_string(gzip.open(os.path.join(D, e["template"])).read())
    info = json.loads(next(a for n in m.graph.node if n.op_type == "neu mode" for a in n.attribute if a.name == "npu_graph_info").s.decode())
    key = info["dotneus"][0]["neu_key"]
    tmpl = bytes(next(i for i in m.graph.initializer if i.name == key).raw_data)
    fields = {int(k): tuple(v) for k, v in e["fields"].items()}
    held = {tuple(s): orc[tuple(s)] for s in e["held_out"]["shapes"] if tuple(s) in orc}
    for s, blob in list(held.items())[:2]:
        add("predict", [tmpl, fields, s], {}, lambda: tf.predict(tmpl, fields, s))
    add("score", [tmpl, fields, held], {}, lambda: tf.score(tmpl, fields, held))
    train = {t: tmpl, **held}
    if len(train) >= 2:
        add("fit", [train], {"tie_break": True}, lambda: tf.fit(train, tie_break=True))
        add("fit", [train], {}, lambda: tf.fit(train))
json.dump(cases, open(sys.argv[1] + "/transpose.json", "w"))
print(len(cases), "transpose cases", sum("error" in c for c in cases), "errors", sorted({c for e in idx for c in [e["template_C"]] + [s[1] for s in e["held_out"]["shapes"]]}))
# Synthetic builds whose varying bytes follow the ceil(C/8) features, which no real form class uses.
q = lambda c: (c + 7) // 8
def synth(r, c):
    b = bytearray(400)
    b[10] = q(c); b[20] = (r * q(c) - 1) & 0xFF; b[30] = (2 * q(c) - 2) & 0xFF; b[40] = (32 * q(c)) & 0xFF
    b[41] = (32 * q(c)) >> 8
    return bytes(b)
train = {(r, c): synth(r, c) for r, c in ((16, 17), (16, 26), (8, 41), (24, 9), (32, 63))}
for kw in ({}, {"tie_break": True}, {"carries": False, "tie_break": True}):
    add("fit", [train], kw, lambda: tf.fit(train, **kw))
fields = tf.fit(train, tie_break=True)
for s in ((16, 33), (40, 57), (8, 9)):
    add("predict", [synth(16, 17), fields, s], {}, lambda: tf.predict(synth(16, 17), fields, s))
add("score", [synth(16, 17), fields, {s: synth(*s) for s in ((16, 33), (40, 57))}], {},
    lambda: tf.score(synth(16, 17), fields, {s: synth(*s) for s in ((16, 33), (40, 57))}))
json.dump(cases, open(sys.argv[1] + "/transpose.json", "w"))
print(len(cases), "transpose cases after synthetic")
