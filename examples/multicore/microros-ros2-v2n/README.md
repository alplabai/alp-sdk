# microros-ros2-v2n

> **Status: M33 slice builds and boots; no ROS 2 round-trip yet.** The A55
> bridge compiles warning-free on a Linux host; the M33 firmware builds to
> `zephyr.elf` for the V2N101 CM33 target on Zephyr 4.5 / zephyr-sdk 1.0.1
> (picolibc; the V2M101 target last on Zephyr 4.4.1) with carried patches to
> `micro_ros_zephyr_module` (`m33_sm/patches/`). On an E1M-V2M103
> (2026-10-07) the image booted on the CM33 and `main()` wrote the resource
> table (rsctbl v1, 1 RPMSG vdev, vrings at `0x4f800000`), no SError. Not
> proven: a ROS 2 topic round-trip with a micro-ROS agent. See
> [What is untested](#what-is-untested).

A **micro-ROS node on the RZ/V2N Cortex-M33** (Zephyr) publishes a
`std_msgs/Int32` counter that **ROS 2 on the Cortex-A55** (Yocto) can
`ros2 topic echo`. This is the teaching example for the ADR 0018
flagship, built as
[ADR 0035](../../../docs/adr/0035-micro-ros-cross-core-transport.md)
Option B: a custom Micro XRCE-DDS transport over the ADR 0016 RPMsg
channel, with an **unmodified** micro-ROS agent on the A55.

```
   Cortex-M33 (Zephyr)                     Cortex-A55 (Yocto)
 +------------------------+          +---------------------------------+
 | rclc publisher         |          | alp-microros-bridge             |
 |   Micro XRCE-DDS client|  RPMsg   |   <alp/rpc.h> "xrce"  <-> UDP   |
 |   custom transport ----+----------+-> 127.0.0.1:8888 --> micro-ROS  |
 |   (open/close/write/   | ADR 0016 |                       agent     |
 |    read -> rpmsg_link) |          |                        |        |
 +------------------------+          |                  ROS 2 / DDS    |
                                     |            ros2 topic echo ...  |
                                     +---------------------------------+
```

```
examples/multicore/microros-ros2-v2n/
├── board.yaml            (a55_cluster + m33_sm + ipc, same ipc: as rpmsg-v2n)
├── README.md             (this file)
├── linux/                (a55_cluster: alp-microros-bridge)
│   ├── CMakeLists.txt
│   └── src/bridge.c
└── m33_sm/               (m33_sm: Zephyr micro-ROS node)
    ├── CMakeLists.txt
    ├── prj.conf          (CONFIG_MICROROS=y + RPMsg Kconfig)
    ├── testcase.yaml     (build_only, real board)
    └── src/
        ├── main.c        (micro-ROS node + the 4 transport callbacks)
        └── rpmsg_link.[ch]  (OpenAMP plumbing -> "send/recv one datagram")
```

## What it shows

- **The custom-transport hook.** `m33_sm/src/main.c` registers four
  callbacks (open/close/write/read) with `rmw_uros_set_custom_transport`
  and passes `framing = false`, because RPMsg already delimits messages.
  No RMW is written or forked; micro-ROS's `rmw_microxrcedds` is used as
  shipped.
- **One new method name over ADR 0016.** XRCE datagrams travel as
  `<alp/rpc.h>` frames with method `xrce`; the bridge and the M33 do not
  invent a wire schema.
- **The bridge** (`linux/src/bridge.c`) is the only thing we own on the
  A55: it forwards `xrce` frames between `alp_rpc_*` and a UDP socket the
  stock `udp4` agent listens on.
- **A start-order-independent session.** The M33 pings the agent until it
  answers, and re-creates the XRCE session if a publish fails, so the
  agent, the bridge and the M33 can be started in any order.

The RPMsg bring-up in `m33_sm/src/rpmsg_link.c` is the bench-proven
sequence from [`../rpmsg-v2n`](../rpmsg-v2n/) (#683/#697/#2374); the
resource table is compiled straight from the SDK's `zephyr/drivers/ipc/`.

## Prerequisites

1. The RPMsg/UIO path works: `../rpmsg-v2n` (`m33_sm` + `linux`) echoes
   4/4 on the board (#2374). This example needs the same UIO nodes and
   reserved window; it does not add its own.
2. The M33 image for **this** example is what remoteproc attaches to
   (only one M33 image runs at a time; stop/replace `rpmsg-v2n`'s).
3. A ROS 2 **Humble** environment on the A55 that provides a micro-ROS
   agent and `ros2`. No agent is packaged in `alp-image-edge` yet (#372),
   so use a Humble container on the board with host networking, or the
   `micro_ros_agent` package built from source.

## Build

From this directory, or from your own copy of it:

```bash
tan build            # both slices; same flow as rpmsg-v2n
tan flash
```

### Inside an SDK checkout (twister / CI)

These commands only work from an alp-sdk checkout, because `gen_example_alp_conf.py` writes `generated/alp.conf` there.

M33 only, for iteration (needs a west workspace, network access, and the ROS 2
colcon build prerequisites the module documents):

```bash
pip3 install colcon-common-extensions catkin_pkg lark 'empy<4'   # empy 4 breaks rosidl's templates
# the per-core Kconfig fragment (git-ignored generated/alp.conf) must exist first
python3 scripts/gen_example_alp_conf.py examples/multicore/microros-ros2-v2n
west build -b alp_e1m_v2n101_m33_sm/r9a09g056n48gbg/cm33 \
    examples/multicore/microros-ros2-v2n/m33_sm -- \
    -DEXTRA_CONF_FILE=generated/alp.conf
```

## Run

On the A55, three processes; any start order works.

```bash
# 1. micro-ROS agent, stock UDP transport (Humble; container shown --
#    a source-built agent runs the same way: micro_ros_agent udp4 --port 8888)
docker run --rm --net=host microros/micro-ros-agent:humble udp4 --port 8888

# 2. the bridge (RPMsg <-> 127.0.0.1:8888); optional args: agent-ip agent-port
alp-microros-bridge

# 3. any ROS 2 Humble shell that shares the agent's DDS domain
ros2 topic list             # expect /alp_counter
ros2 topic echo /alp_counter std_msgs/msg/Int32
# data: 0
# data: 1   (one per second)
```

The bridge speaks to the agent on loopback only, so the link stays on-SoM
(ADR 0035, security note). Pointing it at a non-loopback agent address
works but is outside the ADR's design.

## What is untested

State of this change, precisely:

- **M33 firmware: builds and boots; the micro-ROS session never ran.** The micro-ROS module build (colcon
  cross-compile of rcl/rclc/rmw_microxrcedds at CMake configure time; needs
  network + the ROS 2 Python build tools) and the Zephyr link succeed
  against Zephyr 4.5 / zephyr-sdk 1.0.1 (picolibc). Not verified at runtime:
  that the `.init_array` static initializers of the rosidl typesupport
  objects run, `clock_gettime` behaviour, and whether the 10000-byte main
  stack and 32768-byte heap in `prj.conf` are enough (the module's own
  sample uses 25000 and newlib). The module's serial and UDP transports and
  newlib are not built here.
- **XRCE MTU vs RPMsg payload.** RPMsg carries at most 491 payload bytes
  (496-byte buffer, 5-byte method header). `prj.conf` sets
  `CONFIG_MICROROS_XRCE_DDS_MTU="491"`, which the module maps onto
  `UCLIENT_CUSTOM_TRANSPORT_MTU` (default 512, too large). The value is
  configured but unproven; the actual buffer size from the resource table
  is an ADR 0035 bench item 5.
- **Module patch.** The pinned module has no bring-your-own-transport
  Kconfig choice (its `serial` transport needs a `usart1` node label the
  V2N M33 board lacks). `m33_sm/patches/` carries six patches:
  `0001` adds `MICROROS_TRANSPORT_CUSTOM`; `0002` makes the module's colcon
  cross-build and link work on Zephyr 4.4 with picolibc (see
  `docs/upstream/micro-ros-zephyr-4.4.md`, an upstream PR draft for
  micro-ROS/micro_ros_zephyr_module#158). `0003` and `0004` are only for a
  Clang build (`build.compiler: llvm`, #3200) and change nothing with GCC:
  `0003` passes Clang's `--target` to the colcon cross-build, and `0004`
  compiles it against Clang's own sysroot, so that it finds the C library
  headers. Drop each one once the pinned module passes `--target` itself
  (`0003`) or stops putting its own directory in `CMAKE_SYSROOT` for the
  compile (`0004`); a Clang build of `m33_sm` that still configures without
  it shows when. `0005` keeps the application's
  bare `-Werror` (`CONFIG_COMPILER_WARNINGS_AS_ERRORS`, which twister sets)
  out of the ROS packages, whose own warnings otherwise stop the build in
  `rcutils` with GCC and Clang (#3230). `0006` forwards `<version.h>`, which
  `rcutils` and Micro-XRCE-DDS-Client include, to `<zephyr/version.h>`,
  because Zephyr 4.5 no longer puts the old path on the include path.
  `m33_sm/CMakeLists.txt` applies
  every `patches/*.patch` in order to a per-build copy of the module
  (under the build directory, so the shared west checkout is never touched;
  `-DMICROROS_ZEPHYR_MODULE_DIR=<path>` patches that checkout in place
  instead) and adds its `modules/libmicroros` to `ZEPHYR_EXTRA_MODULES`. Once `west patch` can
  target this nested module, the patches belong in `zephyr/patches.yml`.
  The module builds into its own source directory (the per-build copy),
  so a pristine build directory rebuilds it; with an in-place override, run
  `make -f libmicroros.mk clean` in `modules/libmicroros` (or delete
  `micro_ros_src/build`) after changing Kconfig or the board: colcon caches
  the CMake flags there.
- **Bridge on target.** `bridge.c` builds clean with `-Wall -Wextra
  -Wpedantic` on a Linux host; it has not run on the board or against a
  real agent.
- **Not measured:** loss, ordering, latency, restart recovery (ADR 0035
  bench items 2 and 3), and the CM33 RAM/flash cost of `CONFIG_MICROROS`
  (item 4). Only the M33 -> A55 publish direction exists; the reverse
  (A55 publisher, M33 subscriber, ADR bench item 1) is not implemented.
- **CI:** `m33_sm` is `build_only` against the real board, like
  `../rpmsg-v2n/m33_sm`; `pr-twister-aen.yml` builds it with GCC and
  `pr-twister-llvm.yml` with Clang. There is no `native_sim` build.

## Maintainer decisions

- `m33_sm/src/rpmsg_link.c` duplicates the OpenAMP bring-up from
  `../rpmsg-v2n/m33_sm/src/main.c` so the bench-proven example stays
  untouched. Recommended follow-up: factor one shared platform file after
  this example is bench-proven.
  It also carries the AMP beacon and attach-reset handshake
  (`<alp/protocol/amp_beacon.h>`, beacon version 2): the A55 bridge's
  `yocto_uio_drv` backend refuses to open without the beacon and resets the
  link on every re-attach, so the M33 re-creates its virtio device then.
  Not yet compiled or exercised on silicon.
- `metadata/libraries/micro-ros.yaml` stays Tier B: the Tier A bar also
  needs a CI lane and a bench result, neither of which exists yet.

## Reference

- [ADR 0035](../../../docs/adr/0035-micro-ros-cross-core-transport.md) --
  why this transport; bench checklist.
- [`../rpmsg-v2n`](../rpmsg-v2n/) -- the RPMsg substrate this rides on.
- [`<alp/rpc.h>`](../../../include/alp/rpc.h) -- framed RPC surface.
- [`metadata/libraries/micro-ros.yaml`](../../../metadata/libraries/micro-ros.yaml).
