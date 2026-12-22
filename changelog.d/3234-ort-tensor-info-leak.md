### Fixed — ONNX Runtime backend no longer leaks when an allocation fails while reading tensor info (#3234)

**On the Yocto ONNX Runtime backend, `alp_inference_open()` now releases the tensor's type info and name string when it runs out of memory while reading them.** The open already failed with `ALP_ERR_NOMEM`; only the two small ONNX Runtime allocations were lost.
