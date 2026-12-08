# Axera AX650 QuantPolicy & EditSet (`scripts/uopgen/targets/axera_policy.rb`)

`UopGen::AxeraPolicy` ports `TemplateKey`, `QuantPolicy`, weight-dtype
validation and RMS-error cost selection (`weight_dtype_costs`,
`choose_weight_dtype`, `weight_dtype_for_record`), and serializable template
edits (`TemplateOnly`, `GatherIndexEdit`, `ElementwiseScaleEdit`, `EditSet`)
from `onnx-simplifier/scripts/axera/tinygrad_ax_backend.py`.

Test: `tests/uop/axera/run_policy.sh`.
