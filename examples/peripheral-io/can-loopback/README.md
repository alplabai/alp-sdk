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

The timeout of `alp_can_send()` covers only the wait for a free mailbox. After
that the call blocks until the controller has finished the frame. The app
therefore stops the bus when a send takes longer than 300 ms, so a frame that
never finishes gives `[can] send did not finish` and `RESULT FAIL`, not silence.

A build without `CONFIG_CAN_FD_MODE=y` runs the classic frame only and says so.

**What a PASS does not prove:** the frames stay inside the controller. The
pins, the transceiver, the bus wiring and the bit rate on the wire are not
tested, and no other node has acknowledged a frame.

**Board result (2026-12-29).** E1M-AEN803, M55-HE, program in RAM, internal
loopback through `<alp/can.h>` at 500 kbit/s with a 2 Mbit/s data phase: 2 of 2
runs passed. Each run sent one classic 8-byte frame and one 64-byte CAN-FD frame
with the bit-rate switch, and both came back unchanged (4 frames in total, 0
errors). The first run was cold, the second warm.

The run used a bench image, not this example as it ships: the program ran from
RAM, only P0_4 (CAN RX) was muxed and P0_5 was not, and the shell, SDK console
(`CONFIG_ALP_SDK_CONSOLE=n`), boot banner, hardware info, SoM power layer and
data cache were off. Not tested: the shipped
image started from MRAM, the pins, a transceiver, a second node, normal mode,
M55-HP and E1M-AEN801.

## Normal mode: a real bus

**Do not connect a CAN bus to an E1M-X V2N/V2M module yet.** The routing of its CAN
signals is not confirmed: see [CAN-FD](../../../docs/build-yocto-v2n.md#can-fd).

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

On the E1M-AEN modules the example does not set up the `CAN_STBY` pad (P7_3).
Make sure that the transceiver is not in standby.

The summary line `[can] normal mode: sent=N rx=M` counts in `sent` only the
frames that the controller finished sending, which means that at least one node
acknowledged them. Without another node the controller keeps repeating a frame;
the app stops the bus after 300 ms, prints `[can] send did not finish`, starts
the bus again and goes on with the next frame.

`sent=0` means that no frame was finished. It does not by itself mean that
nobody acknowledged. The lines before the summary help:

- `send did not finish`: the frame never finished. A missing acknowledge is one
  cause.
- only `[can] send id=0x123 -> <error>`: the send failed at once, for example
  because the controller is bus-off (a wrong bit rate or a wiring fault can do
  that). The app does not restart the bus in this case, so later sends can fail
  in the same way.

Normal mode has not been tested on AEN hardware.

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
