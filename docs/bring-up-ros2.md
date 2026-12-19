# ROS 2 on the E1M-V2N / V2M (Cortex-A55, Yocto)

> **Status: BENCH-UNVERIFIED.** The ROS packagegroup and the perception node
> build on the host (see Verification status); nothing here has run on silicon. The HIL spec
> ([`tests/hil/v2n101-x-evk/v2n101-ros2-som-temperature.yaml`](../tests/hil/v2n101-x-evk/v2n101-ros2-som-temperature.yaml))
> is not bench-verified either.

ROS 2 is the **Cortex-A / Yocto** half of the ADR 0018 robotics story
(ADR 0010: Zephyr on the M-cores, Yocto on the A-cores). Alp SDK does not fork
or re-generate ROS 2; it consumes the upstream and vendor layers and adds an
opt-in switch plus one portable-API example on top (ADR 0017).

## What is consumed, what is written

| Piece | Source | ADR 0017 tier |
|---|---|---|
| ROS 2 Jazzy recipes (`rclcpp`, messages, `ament_*`) | upstream [`ros/meta-ros`](https://github.com/ros/meta-ros), branch `scarthgap` (`meta-ros-common` + `meta-ros2` + `meta-ros2-jazzy`) | Tier-1, consumed as-is |
| `ALP_ENABLE_ROS2` switch, `packagegroup-alp-ros`, node recipes | `meta-alp-sdk` (`conf/layer.conf` `BBFILES_DYNAMIC`, `recipes-images/alp-image-common.inc`, `dynamic-layers/ros2-jazzy-layer/`) | Alp glue (no driver) |
| `alp_som_temperature` node | [`examples/v2n/v2n-ros2-som-temperature`](../examples/v2n/v2n-ros2-som-temperature/) | portable `<alp/temperature.h>` only |
| micro-ROS on the CM33 | [ADR 0035](adr/0035-micro-ros-cross-core-transport.md) (Proposed, no implementation) | n/a |

The distro is **Jazzy** (LTS to May 2029), the one `ros/meta-ros` pairs with
Yocto **scarthgap** (`LAYERSERIES_COMPAT_ros2-jazzy-layer = "scarthgap"`).
Renesas' `rzv_ros` compat layer (`meta-rzv2-ros-humble`) is Humble-only and is
not used; the Alp images pick ROS packages through the `alp-ros` feature group.

## Layer wiring

`meta-alp-sdk` never hard-depends on ROS. Its ROS recipes live in
`dynamic-layers/ros2-jazzy-layer/` and are parsed only when the upstream
collection `ros2-jazzy-layer` is in `bblayers.conf`, so builds without
`meta-ros` parse and build as before (no `BBMASK` needed).

Add to the build, after the RZ AI SDK BSP v8.00 layers (see
[`../meta-alp-sdk/README.md`](../meta-alp-sdk/README.md) steps 1-5):

```bash
git clone -b scarthgap https://github.com/ros/meta-ros ../meta-ros
git -C ../meta-ros checkout 8ac866be53a95427e8bec772a07361a529cea3bc   # pinned
bitbake-layers add-layer ../meta-ros/meta-ros-common
bitbake-layers add-layer ../meta-ros/meta-ros2
bitbake-layers add-layer ../meta-ros/meta-ros2-jazzy
```

`conf/distro/include/ros2-jazzy-build.inc` (required by `DISTRO=alp`) masks the
meta-ros recipes that need `meta-qt5` (rviz, rqt, gazebo, ...) and drops the
proprietary Connext RMW; none are in an Alp image.

**Do not put `darknet-drp-ros` or `drp-ai-tvm` from Renesas' `rzv_ros` into an Alp
image.** `recipes-darknet/drp-ai-tvm_2.5.1.bb` ships at `BBFILE_PRIORITY` 99
with `PRODUCT="V2N"` hard-coded and installs a second `libtvm_runtime`, which
collides with `meta-rz-drpai`'s `lib-tvm` (the duplicate runtime #2660
removes).

meta-ros is pinned to `8ac866be53a95427e8bec772a07361a529cea3bc` (`scarthgap`); bump it deliberately and rebuild.

## Opt-in switch

| `ALP_ENABLE_ROS2` | Effect |
|---|---|
| unset (default) | `"1"` if `ros2-jazzy-layer` is in `bblayers.conf`, else `"0"` |
| `"1"` | `alp-ros` image feature honoured: `packagegroup-alp-ros` (rclcpp, message/transport stack, `alp-perception`). Parse error if the layer is missing |
| `"0"` | `alp-ros` is removed from `IMAGE_FEATURES` even if an image requests it |

`alp-image-edge` requests `alp-ros`; `alp-image-base` / `alp-image-prod` do not
(add `IMAGE_FEATURES += "alp-ros"` for a ROS product image). On a deployed unit
constrain DDS discovery (see
[`build-yocto-v2n.md`](build-yocto-v2n.md) "Scope of the hardening").

## Build

Machines: `e1m-v2n101-a55`, `e1m-v2m103-a55` (every V2N/V2M SKU shares the
recipe set).

```bash
# conf/local.conf (optional; defaults on when meta-ros is present)
#   ALP_ENABLE_ROS2 = "1"
MACHINE=e1m-v2n101-a55 bitbake alp-image-edge
MACHINE=e1m-v2m103-a55 bitbake alp-image-edge
MACHINE=e1m-v2n101-a55 bitbake alp-image-edge -c populate_sdk   # colcon SDK
```

The `alp-ros2-temperature` node recipe is **not** in `packagegroup-alp-ros`:
it is bench-unverified. It fetches the pinned release commit of `branch=main`
(`SRCREV` in `recipes-core/alp-sdk/alp-sdk-version.inc`), which carries the
example. Build it explicitly with `bitbake alp-ros2-temperature`, and add it
to the packagegroup once it has been run on the bench.

### Out-of-image build (colcon in the Yocto SDK)

The example is an `ament_cmake` package that needs only `rclcpp`,
`sensor_msgs` and `libalp_sdk.so`:

```bash
source /opt/<distro>/environment-setup-cortexa55-<distro>-linux   # from populate_sdk
mkdir -p ~/ros_ws/src && cd ~/ros_ws/src
ln -s <alp-sdk>/examples/v2n/v2n-ros2-som-temperature alp_som_temperature
cd .. && colcon build --packages-select alp_som_temperature
```

## Run

```bash
ros2 run alp_som_temperature som_temperature_node
ros2 topic echo /alp/soc_temperature      # sensor_msgs/Temperature, degC (SoC die)
ros2 topic echo /alp/som_temperature      # on-module sensor (see below)
```

`/alp/soc_temperature` comes from `alp_temperature_read_die_milli_c()`, whose
Linux backend reads the thermal zones whose type starts with `cpu-thermal`
([`include/alp/temperature.h`](../include/alp/temperature.h)). The on-module
sensor call `alp_temperature_read_milli_c()` is implemented on the Zephyr AEN
backend only today; on V2N/V2M it returns `ALP_ERR_NOSUPPORT`, so the node
logs one notice and `/alp/som_temperature` stays silent until a Linux backend
lands (it would read the upstream `tmp102` hwmon driver's sysfs; no user-space
sensor driver). The node source does not change when it does.

## Licence-gated vendor packages (not in this repo)

ROS 2 itself needs none. The Renesas packages that sit near it are gated and
never enter the public repo: the Mali GPU DDK (`meta-rz-graphics`; the
`rzv_ros` `mali-library` bbappend needs that layer, see above),
the ISP support package, RUHMI and the DRP-AI translator. Public recipes only
reference them opt-in (`ALP_ENABLE_DRPAI` / `RUHMI_DRPAI_TVM_DIR`); Alp-built
images use the private mirror.

## micro-ROS on the CM33

Out of scope here. The decision record is
[ADR 0035](adr/0035-micro-ros-cross-core-transport.md): an XRCE custom
transport over the ADR 0016 RPMsg framed transport plus a micro-ROS agent on
Linux. Tracked in #373 / #375.

## Verification status

| Claim | Status |
|---|---|
| Layer names / distro / `scarthgap` compat | `bitbake -p` parses with meta-ros `8ac866be` (Jazzy) |
| Recipes parse without `meta-ros` | by construction (`BBFILES_DYNAMIC`); not run |
| `packagegroup-alp-ros` + `alp-perception` build (`e1m-v2m103-a55`) | built 2026-12-17, `bitbake -k packagegroup-alp-ros alp-perception -c package_write_rpm`, exit 0 |
| `alp-image-edge` builds with ROS on V2N/V2M | not re-run on Jazzy |
| Node publishes on silicon | not run; HIL spec not bench-verified |
