### Fixed — a DEEPX runtime error during `alp_deepx_inference_bind_cores()` no longer aborts the application (#3179)

**If reading the new engine's outputs throws, `alp_deepx_inference_bind_cores()` now returns `ALP_ERR_IO` and the handle keeps running on its old cores.** Before, the C++ exception left the C function. `alp_inference_get_input()` and `alp_inference_get_output()` on a DEEPX handle now return `ALP_ERR_IO` in the same way. Covered by a host test, not run on a board.
