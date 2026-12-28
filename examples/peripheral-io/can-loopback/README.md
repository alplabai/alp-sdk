# can-loopback

Per-peripheral example for `<alp/can.h>`.  Brings up CAN0 in
loopback mode, sends a classic and a CAN-FD frame, and checks that
both come back unchanged.

## What this shows

- Opening a CAN bus by its portable board name (`BOARD_CAN0`) with
  `loopback = true`.
- Frame construction with `alp_can_frame_t`: a classic frame
  (11-bit ID, 8 bytes) and a CAN-FD frame (64 bytes, bit-rate
  switch, 500 kbit/s and 2 Mbit/s).
- Filter installation, and a receive callback that only hands the
  frame to a queue. On the E1M-AEN modules the callback runs in an
  interrupt.

## Build

From this directory, or from your own copy of it:

```bash
tan build
tan flash
```

`tan` builds one image per Zephyr core on the SoM: a core this `board.yaml` does not declare gets the SDK's idle `alp-stock-shim` image (on an E1M-AEN SoM, `m55_he` here, in `build/m55_he-zephyr/`); see [docs/heterogeneous-builds.md](../../../docs/heterogeneous-builds.md).

The files in `boards/` enable CAN0 and CAN-FD on the E1M-AEN801 and
E1M-AEN803, for both M55 cores. To run the app on the other M55 core,
rename the core in `board.yaml` from `m55_hp` to `m55_he`.

## Reading the result

The app compares ID, flags, length and payload of each frame and prints one
result line, then `[can] done`:

| Line | Meaning |
|---|---|
| `[can] RESULT PASS` | every frame came back unchanged |
| `[can] RESULT FAIL` | a call failed, or a frame was lost or changed; the line before says which |
| `[can] RESULT SKIP` | no usable CAN controller: the SoC has none, or the board's devicetree has no `alp-can0` alias |

A build without `CONFIG_CAN_FD_MODE=y` runs the classic frame only and says so.

**What a PASS does not prove:** the frames stay inside the controller. The
pins, the transceiver, the bus wiring and the bit rate on the wire are not
tested, and no other node has acknowledged a frame.

On the E1M-AEN modules this example is built in CI but has not been run on a
board yet.

## Normal mode: a real bus

Add this to `prj.conf`:

```
CONFIG_CAN_EXAMPLE_NORMAL_MODE=y
```

The app then sends one frame per second for 10 seconds
(`CONFIG_CAN_EXAMPLE_NORMAL_SECONDS`) and counts the frames that other nodes
send. It prints no PASS or FAIL, because it cannot know what the other node
sent. You need:

- a working CAN transceiver between the module and the bus,
- a bus with termination at both ends,
- at least one other node with the same bit rates. With CAN-FD on, that node
  must support CAN-FD too.

Without another node nobody acknowledges the frames, so the controller keeps
repeating the first one. Normal mode has not been tested on AEN hardware.

## Inside an SDK checkout (twister / CI)

These commands only work from an alp-sdk checkout, because `scripts/gen_example_alp_conf.py` writes `generated/alp.conf` there.

On `native_sim` a simulated controller returns the frames, so the whole
example runs without hardware:

```bash
# writes examples/peripheral-io/can-loopback/generated/alp.conf, which west reads below (#866)
python3 scripts/gen_example_alp_conf.py examples/peripheral-io/can-loopback
west build -b native_sim/native/64 examples/peripheral-io/can-loopback \
    -- -DEXTRA_CONF_FILE=generated/alp.conf -DEXTRA_ZEPHYR_MODULES=$(pwd)
west build -t run
```

## Reference

- [`<alp/can.h>`](../../../include/alp/can.h)
