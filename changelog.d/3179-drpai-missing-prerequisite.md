### Fixed — `alp_inference_open()` names a missing DRP-AI prerequisite instead of returning a bare `ALP_ERR_IO` (#3179)

**On the Yocto DRP-AI3 backend, a device node or lock file that is missing or not accessible to the calling user now fails the open with `ALP_ERR_NOSUPPORT`.** The SDK prints the path and `errno` on stderr, for example `[alp_sdk][inference_drpai] missing DRP-AI prerequisite /run/alp/drpai.lock: No such file or directory (errno 2)`. It covers `/dev/drpai0`, `/run/alp/drpai.lock`, and, when the model load fails, `/dev/rgnmm` and `/dev/rgnmmbuf`.

`ALP_ERR_IO` now means that the model itself did not load, or another device or file error. If your application treats `ALP_ERR_IO` as "no DRP-AI on this board", check for `ALP_ERR_NOSUPPORT` instead. `ALP_ERR_BUSY` and `ALP_ERR_TIMEOUT` for a contended driver are unchanged.
