### Added — a test for Bluetooth GATT answers that come after the time limit (#3254)

**The fix of #1620 now has a test of the real read and write functions.** `tests/zephyr/ble_gatt_server/src/late_answer.c` replaces the Bluetooth host of Zephyr with a simulated slow peer and runs on native_sim. The answer comes after the time limit, exactly at it, or after a disconnect. The test checks the return code, that the host keeps its own context until it has answered, that nothing is written into the caller's buffers after the call has returned, that each context comes back, and that the next call works. No test with two real Bluetooth devices was done.

### Fixed — reading an empty Bluetooth characteristic reported a timeout (#3254)

**`alp_ble_gatt_read()` on the Zephyr Bluetooth backend now returns `ALP_OK` with a length of 0 when the value of the characteristic is empty.** Before, it returned `ALP_ERR_TIMEOUT` at once, although the peer had answered. Tested on native_sim with a simulated peer, not with a real Bluetooth device.
