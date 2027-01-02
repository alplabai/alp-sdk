# usb-host-storage

Opens the USB host role via `<alp/usb.h>`, so that Zephyr's host stack
enumerates an attached USB device on the E1M-AEN401 Cortex-M55-HP.

## Status

**Not yet verified on silicon.**

The xHCI driver (`zephyr/drivers/usb/uhc/uhc_xhci.c`, Alif glue in
`uhc_xhci_alif.c`) runs under Zephyr's USB host stack.  `tests/zephyr/uhc_xhci`
tests enumeration, control, bulk, interrupt and isochronous transfers on
native_sim against a model of the controller.  Clocks, PHY and VBUS are not part
of that test.  The controller is at `0x48200000` / IRQ 101, from the Alif DFP
`soc.h` (AE402FA0E5597).

Zephyr has no mass-storage host class, so this example ends at the enumerated
device: it does not read the disk.  Devices behind a hub need `CONFIG_USBH_HUB_CLASS=y`;
the driver supports them, but no test covers that yet.

The controller does not reach the DTCM of the core, so `boards/*.overlay` moves the
RAM of the image to SRAM0.  The EVK does not report a plugged-in device to the
controller either: the driver looks for one when the host is enabled, and does not
notice when it is removed.

## Build

From this directory, or from your own copy of it:

```bash
tan build
tan flash
```

`tan` builds one image per Zephyr core on the SoM: a core this `board.yaml` does not declare gets the SDK's idle `alp-stock-shim` image (on an E1M-AEN SoM, `m55_he` here, in `build/m55_he-zephyr/`); see [docs/heterogeneous-builds.md](../../../docs/heterogeneous-builds.md).

### Inside an SDK checkout (twister / CI)

These commands only work from an alp-sdk checkout, because `scripts/gen_example_alp_conf.py` writes `generated/alp.conf` there.

```bash
# From the alp-sdk root.  generated/alp.conf turns on the USB host stack.
python3 scripts/gen_example_alp_conf.py examples/peripheral-io/usb-host-storage
west build \
    -b alp_e1m_aen401_m55_hp/ae402fa0e5597le0/rtss_hp \
    examples/peripheral-io/usb-host-storage \
    -d /tmp/usb_host \
    -- -DEXTRA_CONF_FILE=generated/alp.conf -DEXTRA_ZEPHYR_MODULES=$PWD

# Flash (SETOOLS -- alif_flash runner):
west flash -d /tmp/usb_host
```

## What it does

Plug the USB device in before the application starts.

1. Calls `alp_usb_host_open()` which drives `usbh_init()` on the xHCI
   controller context (`alp_usbh`, bound to the `zephyr_uhc0` DT node at
   `0x48200000`).
2. Calls `alp_usb_host_enable()` which drives `usbh_enable()`.
3. Waits 2 seconds while the host stack enumerates the device.
4. Calls `alp_usb_host_disable()` then `alp_usb_host_close()`.

## Still to do on hardware

- Enumerate a full-speed and a high-speed device.
- Unplug and plug in again, with a transfer in progress.  This needs a carrier
  whose port reports the connection, which the EVK does not.

## Sibling example

- USB device mode (CDC-ACM) on the same silicon, via
  `<alp/usb.h>`'s `alp_usb_device_*` API, is not shipped as an
  example yet -- no `examples/peripheral-io/usb-device-cdc/` exists
  today.
