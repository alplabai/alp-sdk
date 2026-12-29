### Added — `can-loopback` checks what it receives, and runs CAN-FD on the E1M-AEN801 and E1M-AEN803 (#914)

**`examples/peripheral-io/can-loopback` now gives a verdict.** It used to send one classic frame, never looked at the received data and ended the same way after a failure. It now compares ID, flags, length and payload, and prints `[can] RESULT PASS`, `RESULT FAIL` or `RESULT SKIP`.

- **CAN-FD:** builds with `CONFIG_CAN_FD_MODE=y` also send a 64-byte frame with the bit-rate switch, at 500 kbit/s and 2 Mbit/s.
- **AEN boards:** the example now enables CAN0 on the E1M-AEN801 and E1M-AEN803, for both M55 cores. Before, `alp_can_open()` returned no handle there.
- **Real bus:** `CONFIG_CAN_EXAMPLE_NORMAL_MODE=y` turns loopback off, sends one frame per second and counts the frames of other nodes. It needs a transceiver and a second node, and gives no verdict.
- **No silent hang:** `alp_can_send()` can block without limit when a frame never finishes, for example when no node acknowledges it. The example stops the bus after 300 ms, prints `[can] send did not finish` and goes on.
- **CI runs the whole path:** on `native_sim` the example now uses Zephyr's simulated CAN controller instead of stopping at open.
- The hardware test `tests/hil/_common/can-loopback.yaml` expected a line that the example never printed. It now matches, and needs `RESULT PASS`.

Internal loopback passed in 2 of 2 runs on an E1M-AEN803 M55-HE with the program in RAM and only the CAN RX pad muxed: one classic frame and one CAN-FD frame each, 4 frames in total, 0 errors. No frame has been exchanged with a second CAN node. Pins, transceiver, normal mode, M55-HP and E1M-AEN801 are not tested on a board.
