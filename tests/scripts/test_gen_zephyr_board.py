# SPDX-License-Identifier: Apache-2.0
"""
Byte-for-byte regression gate for `scripts/gen_zephyr_board.py`
(`--emit zephyr-board`, issue #523).

Two things are pinned:

1. `emit_zephyr_board()` reproduces the committed `zephyr/boards/alp/*`
   board-tree files byte-for-byte, for every (SKU, core) this generator
   claims to fully or partially cover.  A change to the generator, the
   SoM presets, or the SoC JSON that drifts the committed board tree
   fails here -- the same "generated artefacts are byte-stable" contract
   `check_emit_snapshots.py` / `pr-generated-files.yml` hold for the
   other emitters.
2. The `scripts/alp_project.py --emit zephyr-board` CLI wiring actually
   writes those files to `--output`.

`e1m_v2n101_m33_sm` / `e1m_v2m101_m33_sm` are fully covered: the three
family-agnostic files (`board.yml`, `Kconfig.alp_<board>`, the twister
`.yaml`) PLUS the pinctrl `.dtsi`, `_defconfig` (#655 slice 1), and the
board `.dts` (#655 slice 2), all generated from
`metadata/e1m_modules/v2n/supervisor-links.yaml` plus the SoM preset and
SoC JSON.  `Kconfig.defconfig` doesn't exist for this family at all (see
the module docstring in `gen_zephyr_board.py`), so it stays outside
either board's claim set.
"""

from __future__ import annotations

import copy
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "scripts"))

import gen_zephyr_board as gzb  # noqa: E402
from gen_zephyr_board import ZephyrBoardEmitError, _load_soc_spec, emit_zephyr_board  # noqa: E402
import validate_metadata as validate_metadata_module  # noqa: E402

BOARDS_ROOT = REPO / "zephyr" / "boards" / "alp"

# Files that live in a generated board directory but are HAND-MAINTAINED, so
# `--emit zephyr-board` is not expected to write them.
#
# Everything else in that directory must round-trip byte-for-byte -- that is the
# whole point of this test, and the reason board files are generated from YAML
# rather than edited in place. So this set is an EXEMPTION LIST, not a
# convenience: a file added here stops being checked at all, and a generated
# file that quietly lands in it would drift forever with nothing red.
#
#   board.cmake  -- the runner/flash wiring, hand-written per board.
#   Kconfig      -- selects the custom E8 MPU region table. Zephyr's
#                   hwm_v2.cmake unconditionally osources a bare `Kconfig` in a
#                   board directory whether or not it exists, which is what lets
#                   a hand-maintained file survive regeneration here exactly as
#                   board.cmake does. Its own header says so; the GENERATED
#                   Kconfig files in the same directory are named
#                   `Kconfig.<board>` / `Kconfig.defconfig` and carry
#                   "DO NOT EDIT BY HAND", so the two are distinguishable by
#                   name rather than by convention.
HAND_MAINTAINED = frozenset({"board.cmake", "Kconfig"})
METADATA_ROOT = REPO / "metadata"

# The board directories whose committed tree is pinned byte-for-byte below.
# Single source of truth: the per-board test methods read this, and
# `test_every_committed_board_is_accounted_for` cross-checks it against the
# directories that actually exist under zephyr/boards/alp/.
PARITY_COVERED: dict[str, tuple[str, str]] = {
    "e1m_aen801_m55_hp": ("E1M-AEN801", "m55_hp"),
    "e1m_aen801_m55_he": ("E1M-AEN801", "m55_he"),
    # E1M-AEN803 (#2084): same E8 silicon/variant as AEN801, dual-external-
    # memory BOM (both OSPI0 memories fitted); generated the same way.
    "e1m_aen803_m55_hp": ("E1M-AEN803", "m55_hp"),
    "e1m_aen803_m55_he": ("E1M-AEN803", "m55_he"),
    # V2N/V2M: `emit_zephyr_board()` now also claims the pinctrl.dtsi,
    # _defconfig (#655 slice 1) and the board `.dts` (#655 slice 2), all
    # sourced from metadata/e1m_modules/v2n/supervisor-links.yaml plus the
    # SoM preset / SoC JSON, alongside the three family-agnostic files --
    # `_assert_matches_committed()` below diffs every file the generator
    # returns, so no separate file list is needed here.
    "e1m_v2n101_m33_sm": ("E1M-V2N101", "m33_sm"),
    "e1m_v2m101_m33_sm": ("E1M-V2M101", "m33_sm"),
    "e1m_v2n104_m33_sm": ("E1M-V2N104", "m33_sm"),
    "e1m_v2m104_m33_sm": ("E1M-V2M104", "m33_sm"),
}

# Board directories that are committed but CANNOT be emitted at all today, with
# the specific missing generator input that blocks each one.  Issue #1332: these
# two were absent from the parity list with nothing recording why, so a
# generator change updated the four boards above and left these behind with no
# test red -- exactly what happened to the MRAM partition table in #1289.
#
# This is NOT a permanent exemption.  `test_non_emittable_boards_still_blocked`
# asserts each entry still raises, so the moment the missing input lands the
# test goes RED and tells you to move the board into PARITY_COVERED.  Nothing
# here is skipped silently.
NOT_EMITTABLE: dict[str, str] = {
    "e1m_aen401_m55_hp":
        "metadata/socs/alif/ensemble/e4.json has no `zephyr_peripherals_dtsi`; "
        "the AEN401 board tree stays hand-written (its E4 camera, power and "
        "xHCI nodes have no generator path). Its on-module dtsi IS generator "
        "output, pinned by test_aen401_on_module_dtsi_is_generator_output",
    "e1m_aen601_m55_hp":
        "metadata/socs/alif/ensemble/e6.json has no `zephyr_peripherals_dtsi`; "
        "alp-sdk ships no zephyr/dts/alif/ensemble_e6_peripherals.dtsi for the "
        "E6's own peripheral/NPU node set (the E8 overlay is different silicon)",
}


def _sku_and_core(board_dir: str) -> tuple[str, str]:
    """`e1m_aen401_m55_hp` -> `("E1M-AEN401", "m55_hp")`."""
    parts = board_dir.split("_")
    return f"E1M-{parts[1].upper()}", "_".join(parts[2:])


class TestGenZephyrBoardByteEquivalence(unittest.TestCase):
    """Regenerate each covered board and diff every produced file against
    the committed tree, byte-for-byte."""

    def _assert_matches_committed(self, sku: str, core_id: str, board_dir: str) -> None:
        files = emit_zephyr_board(sku, core_id, METADATA_ROOT)
        self.assertTrue(files, f"generator produced no files for {sku}/{core_id}")
        committed_dir = BOARDS_ROOT / board_dir
        claimed_names: set[str] = set()
        for relpath, content in files.items():
            _, fname = relpath.split("/", 1)
            claimed_names.add(fname)
            committed_path = committed_dir / fname
            self.assertTrue(
                committed_path.is_file(),
                f"generator produced {fname!r} but no committed file exists "
                f"at {committed_path}")
            committed = committed_path.read_text(encoding="utf-8")
            self.assertEqual(
                committed, content,
                f"generated {fname} for {sku}/{core_id} drifted from the "
                f"committed {committed_path} -- regenerate or fix the source")
        # Reverse direction: every committed file NOT in HAND_MAINTAINED must
        # be something the generator actually claims. Only forward-checking
        # (generated -> committed, above) would miss a hand-added file
        # quietly sitting in a generated board directory -- exactly the kind
        # of drift this byte-equivalence gate exists to catch. Runs for
        # every PARITY_COVERED board (AEN801, AEN803, V2N101, V2M101 today),
        # not just one hardcoded directory.
        for committed_path in committed_dir.iterdir():
            if not committed_path.is_file() or committed_path.name in HAND_MAINTAINED:
                continue
            self.assertIn(
                committed_path.name, claimed_names,
                f"{committed_path} is committed under {board_dir} but the "
                f"generator for {sku}/{core_id} never claims it, and it is "
                f"not in HAND_MAINTAINED -- either the generator is missing "
                f"this file or it is a stray hand-added file")

    def _parity(self, board_dir: str) -> None:
        sku, core_id = PARITY_COVERED[board_dir]
        self._assert_matches_committed(sku, core_id, board_dir)

    def test_aen801_m55_hp_full_tree(self) -> None:
        self._parity("e1m_aen801_m55_hp")

    def test_aen801_m55_he_full_tree(self) -> None:
        self._parity("e1m_aen801_m55_he")

    def test_every_aen_som_lists_all_four_ospi_pads_as_wired(self) -> None:
        # AEN801 has no ext-flash / ext-ram domain node, so P15_6 / P15_7 are claimed
        # only through this property (alp_som_power_lpgpio_claimed() must be 0xFF).
        for board_dir in ("e1m_aen801_m55_he", "e1m_aen803_m55_he"):
            dts = next((BOARDS_ROOT / board_dir).glob("*_rtss_he.dts")).read_text(encoding="utf-8")
            self.assertIn("alp,wired-lpgpio-pads = <2 3 6 7>;", dts, board_dir)

    def test_aen803_m55_hp_full_tree(self) -> None:
        self._parity("e1m_aen803_m55_hp")

    def test_aen803_m55_he_full_tree(self) -> None:
        self._parity("e1m_aen803_m55_he")

    def test_v2n101_m33_sm_family_agnostic_files(self) -> None:
        self._parity("e1m_v2n101_m33_sm")

    def test_v2n_gd32_pads_are_a_dedicated_node_not_alp_pins_entries(self) -> None:
        # P71 (SWCLK / bridge ATTN), P70 (SWDIO) and P74 (NRST) must NEVER be
        # entries of the positional alp,pin-array: its index 0 is the GD32 SPI
        # chip-select (P97 = GD32 PA8), so a drifted shared index would drive
        # it.  They are published as the dedicated alp,gd32-pads node.
        for sku in ("E1M-V2N101", "E1M-V2M101"):
            files = emit_zephyr_board(sku, "m33_sm", METADATA_ROOT)
            dts = next(c for r, c in files.items() if r.endswith(".dts"))
            pins = re.search(r"alp_pins: alp-pins \{(.*?)\n\t\};", dts, re.S)
            self.assertIsNotNone(pins, sku)
            self.assertEqual(
                re.findall(r"<&gpio\d+ \d+ [A-Z_]+>", pins.group(1)),
                ["<&gpio9 7 GPIO_ACTIVE_LOW>"],
                f"{sku}: alp_pins must still hold only the SPI chip-select")
            node = re.search(r"gd32_pads: gd32-pads \{(.*?)\n\t\};", dts, re.S)
            self.assertIsNotNone(node, f"{sku}: no alp,gd32-pads node")
            self.assertIn('compatible = "alp,gd32-pads"', node.group(1))
            for prop, spec in (("swdio", "<&gpio7 0 GPIO_ACTIVE_HIGH>"),
                               ("swclk", "<&gpio7 1 GPIO_ACTIVE_HIGH>"),
                               ("nrst", "<&gpio7 4 GPIO_ACTIVE_HIGH>"),
                               ("attn", "<&gpio7 1 GPIO_ACTIVE_HIGH>")):
                self.assertIn(f"{prop}-gpios = {spec};", node.group(1))
            self.assertIn("&gpio7 {", dts)

    def test_v2n_attn_pad_is_routed_to_a_tint_slot(self) -> None:
        # Without `irqs` on the port the RZ GPIO driver has no TINT route for P71
        # and alp_gpio_irq_enable(ATTN) returns NOSUPPORT.
        for sku in ("E1M-V2N101", "E1M-V2M101"):
            files = emit_zephyr_board(sku, "m33_sm", METADATA_ROOT)
            dts = next(c for r, c in files.items() if r.endswith(".dts"))
            self.assertIn('&tint31 {\n\tstatus = "okay";\n};', dts, sku)
            self.assertIn(
                '&gpio7 {\n\tstatus = "okay";\n\tirqs = <&tint31 1>;\n};', dts, sku)

    def test_attn_tint_slot_refused_when_pads_block_is_skipped(self) -> None:
        # swdio on CS0's gpio node skips the whole pads block, which would drop
        # the TINT route silently; the generator must refuse instead.
        real = gzb._load_supervisor_links(METADATA_ROOT)
        links = copy.deepcopy(real)
        links["gd32_pads"]["swdio"]["gpio_node"] = (
            links["gd32_spi"]["gpio_chip_select"]["gpio_node"])
        self.assertIsNotNone(links["gd32_pads"]["attn"].get("tint_slot"))
        with mock.patch.object(gzb, "_load_supervisor_links", return_value=links):
            with self.assertRaisesRegex(SystemExit, "pads block is skipped"):
                emit_zephyr_board("E1M-V2N101", "m33_sm", METADATA_ROOT)

    def test_v2m101_m33_sm_family_agnostic_files(self) -> None:
        self._parity("e1m_v2m101_m33_sm")

    def test_n48_twin_board_trees_match_the_generator(self) -> None:
        self._parity("e1m_v2n104_m33_sm")
        self._parity("e1m_v2m104_m33_sm")

    def test_every_committed_board_is_accounted_for(self) -> None:
        """No committed board tree may sit outside BOTH lists (#1332).

        The original defect was silence: `e1m_aen401_m55_hp` /
        `e1m_aen601_m55_hp` were simply absent, so nothing recorded that they
        were uncovered or why.  A newly added board directory now has to be
        placed deliberately -- pinned in PARITY_COVERED, or listed in
        NOT_EMITTABLE with its blocking reason.
        """
        committed = {p.name for p in BOARDS_ROOT.iterdir() if p.is_dir()}
        accounted = set(PARITY_COVERED) | set(NOT_EMITTABLE)
        self.assertEqual(
            committed - accounted, set(),
            "committed board tree(s) covered by neither PARITY_COVERED nor "
            "NOT_EMITTABLE -- add them to one (see #1332)")
        self.assertEqual(
            accounted - committed, set(),
            "PARITY_COVERED / NOT_EMITTABLE name board directories that do "
            "not exist under zephyr/boards/alp/")
        self.assertEqual(
            set(PARITY_COVERED) & set(NOT_EMITTABLE), set(),
            "a board cannot be both parity-pinned and non-emittable")

    def test_non_emittable_boards_still_blocked(self) -> None:
        """Each NOT_EMITTABLE entry must STILL fail to emit.

        This is what keeps the exemption from becoming permanent: once the
        missing input lands, `emit_zephyr_board()` succeeds, this test goes red,
        and the board has to be moved into PARITY_COVERED -- where a drift like
        #1289's stale MRAM partition table would have been caught.
        """
        for board_dir, reason in NOT_EMITTABLE.items():
            with self.subTest(board=board_dir):
                sku, core_id = _sku_and_core(board_dir)
                with self.assertRaises(
                        ZephyrBoardEmitError,
                        msg=(f"{board_dir} now emits -- move it from "
                             f"NOT_EMITTABLE into PARITY_COVERED and pin its "
                             f"committed tree (recorded blocker was: {reason})")):
                    emit_zephyr_board(sku, core_id, METADATA_ROOT)

    def test_aen_hand_maintained_files_stay_hand_authored(self) -> None:
        """`board.cmake` and the bare `Kconfig` are explicitly out of scope
        (see module docstring); confirm the generator doesn't claim either,
        so a future contributor who forgets the exclusion notices
        immediately.  `Kconfig`'s absence is otherwise SILENT -- the build
        succeeds on Zephyr's generic FLASH_0/SRAM_0 MPU fallback."""
        files = emit_zephyr_board("E1M-AEN801", "m55_hp", METADATA_ROOT)
        claimed = {relpath.split("/", 1)[1] for relpath in files}
        self.assertEqual(
            claimed & HAND_MAINTAINED, set(),
            "board.cmake / Kconfig should stay hand-authored -- see "
            "gen_zephyr_board.py's NOT GENERATED docstring section")

    def test_v2n_full_tree_claimed(self) -> None:
        """V2N101 now claims all six board-tree files -- `.dts` included
        (#655 slice 2; slice 1 covered everything but the `.dts`).
        `Kconfig.defconfig` isn't in this set because it doesn't exist for
        this family at all (see the module docstring), not because it's
        exempt -- there's nothing hand-authored left to ratchet against
        here, unlike the AEN `board.cmake`/`Kconfig` exemptions."""
        files = emit_zephyr_board("E1M-V2N101", "m33_sm", METADATA_ROOT)
        claimed = {relpath.split("/", 1)[1] for relpath in files}
        self.assertEqual(
            claimed,
            {
                "board.yml",
                "Kconfig.alp_e1m_v2n101_m33_sm",
                "alp_e1m_v2n101_m33_sm_r9a09g056n48gbg_cm33.yaml",
                "alp_e1m_v2n101_m33_sm-pinctrl.dtsi",
                "alp_e1m_v2n101_m33_sm_r9a09g056n48gbg_cm33_defconfig",
                "alp_e1m_v2n101_m33_sm_r9a09g056n48gbg_cm33.dts",
            },
        )

    def test_v2n_family_dts_declares_the_cm33_watchdog(self) -> None:
        """Both V2N-family CM33 boards emit `wdt0` DISABLED (an expiry resets
        the whole SoM) with alias `alp-wdt0`, taking base/size/clock from the
        SoC spec's `m33_sm` `watchdog` block instead of a generator literal."""
        wdt = gzb._find_core(
            json.loads((METADATA_ROOT / "socs/renesas/rzv2n/n44.json")
                       .read_text(encoding="utf-8")), "m33_sm")["watchdog"]
        for sku in ("E1M-V2N101", "E1M-V2M101"):
            with self.subTest(sku=sku):
                dts = next(c for r, c in emit_zephyr_board(
                    sku, "m33_sm", METADATA_ROOT).items() if r.endswith(".dts"))
                self.assertIn("alp-wdt0 = &wdt0;", dts)
                node = dts.split("wdt0: watchdog@", 1)[1].split("};", 1)[0]
                self.assertTrue(node.startswith(wdt["base"][2:] + " {"))
                self.assertIn('compatible = "renesas,rzv-wdt";', node)
                self.assertIn(f"reg = <{wdt['base']} {wdt['size']}>;", node)
                self.assertIn(f"clock-freq = <{wdt['counting_clock_hz']}>;", node)
                self.assertIn('status = "disabled";', node)

    def test_v2m_dts_carries_the_openamp_block(self) -> None:
        """E1M-V2M101 is the same RZ/V2N die as E1M-V2N101, so it sets
        `topology.m33_sm.openamp_ipc: true` too (#1948) and its `.dts`
        carries the same OpenAMP/MHU-B carve-out."""
        files = emit_zephyr_board("E1M-V2M101", "m33_sm", METADATA_ROOT)
        dts = files["alp_e1m_v2m101_m33_sm/alp_e1m_v2m101_m33_sm_r9a09g056n48gbg_cm33.dts"]
        self.assertIn("openamp_shm: memory@9f700000", dts)
        self.assertIn("mbox1: mhu@", dts)

    def test_v2n_v2m_audit_cm33_outputs(self) -> None:
        """Pin the CM33 audit outputs (CM33-01/14/M2) on both SKUs: sci0 RXD
        pull-up, enabled-only `supported:`, and the RAM console (node is a
        `zephyr,memory-region`, size matches CONFIG_RAM_CONSOLE_BUFFER_SIZE)."""
        for sku, d in (("E1M-V2N101", "e1m_v2n101_m33_sm"),
                       ("E1M-V2M101", "e1m_v2m101_m33_sm")):
            files = emit_zephyr_board(sku, "m33_sm", METADATA_ROOT)
            base = f"alp_{d}/alp_{d}"
            dts = files[f"{base}_r9a09g056n48gbg_cm33.dts"]
            cfg = files[f"{base}_r9a09g056n48gbg_cm33_defconfig"]
            yml = files[f"{base}_r9a09g056n48gbg_cm33.yaml"]
            pin = files[f"{base}-pinctrl.dtsi"]
            self.assertIn("bias-pull-up;", pin)
            self.assertRegex(yml, r"supported:\s*- gpio\s*- spi\s")
            self.assertNotRegex(yml, r"-\s*(i2c|uart)\b")
            self.assertNotRegex(cfg, r"(?m)^CONFIG_UART_INTERRUPT_DRIVEN=")
            self.assertIn("CONFIG_RAM_CONSOLE=y", cfg)
            self.assertIn("zephyr,ram-console = &ram_console;", dts)
            m = re.search(r"ram_console: memory@9f710000 \{(.*?)\};", dts, re.S)
            self.assertIsNotNone(m)
            node = m.group(1)
            self.assertIn('compatible = "zephyr,memory-region";', node)
            self.assertIn('zephyr,memory-region = "RAM_CONSOLE";', node)
            self.assertIn("reg = <0x9f710000 0x4000>;", node)
            self.assertIn("CONFIG_RAM_CONSOLE_BUFFER_SIZE=16384", cfg)
            self.assertRegex(cfg, r"(?m)^CONFIG_LOG_PRINTK=n$")

    def test_v2n_ram_console_inside_openamp_window_and_clear_of_ipc(self) -> None:
        """The RAM console must sit inside `openamp_shm` and overlap none of
        the rsctbl / mhu1_shm / vring_* regions (parsed from the same dts,
        so a moved IPC region fails here, not on silicon)."""
        for sku, d in (("E1M-V2N101", "e1m_v2n101_m33_sm"),
                       ("E1M-V2M101", "e1m_v2m101_m33_sm")):
            dts = emit_zephyr_board(sku, "m33_sm", METADATA_ROOT)[
                f"alp_{d}/alp_{d}_r9a09g056n48gbg_cm33.dts"]
            regs = {
                label: (int(base, 16), int(base, 16) + int(size, 16))
                for label, base, size in re.findall(
                    r"(\w+): memory@\w+ \{[^}]*?reg = <(0x[0-9a-f]+) (0x[0-9a-f]+)>;",
                    dts)
            }
            lo, hi = regs.pop("ram_console")
            win_lo, win_hi = regs.pop("openamp_shm")
            self.assertTrue(win_lo <= lo and hi <= win_hi, sku)
            ipc = {k: v for k, v in regs.items()
                   if k in ("rsctbl", "mhu1_shm") or k.startswith("vring_")}
            self.assertEqual(len(ipc), 6, f"{sku}: {sorted(ipc)}")
            for label, (a, b) in ipc.items():
                self.assertTrue(hi <= a or b <= lo, f"{sku}: ram_console overlaps {label}")

    def test_openamp_ipc_false_drops_the_block(self) -> None:
        """No committed board sets `openamp_ipc: false` any more, so the
        shorter path is exercised on a preset with the flag cleared: it must
        not leak any of the OpenAMP/MHU-B or CAN-FD-analysis content."""
        real = gzb._resolve_sku

        def cleared(sku, root):
            preset = copy.deepcopy(real(sku, root))
            preset["topology"]["m33_sm"]["openamp_ipc"] = False
            return preset

        with mock.patch.object(gzb, "_resolve_sku", cleared):
            files = emit_zephyr_board("E1M-V2M101", "m33_sm", METADATA_ROOT)
        dts = files["alp_e1m_v2m101_m33_sm/alp_e1m_v2m101_m33_sm_r9a09g056n48gbg_cm33.dts"]
        self.assertNotIn("OpenAMP", dts)
        self.assertNotIn("reserved-memory", dts)
        self.assertNotIn("mbox1: mhu@", dts)
        self.assertNotIn("No &canfd node", dts)

    def test_families_list_is_load_bearing_for_v2m(self) -> None:
        """`supervisor-links.yaml`'s `families:` list gates
        `emit_zephyr_board()`'s V2N/V2M branch (#655 review), not a
        hardcoded `("v2n", "v2n-m1")` tuple -- dropping `v2n-m1` from it
        must stop E1M-V2M101 from emitting the pinctrl.dtsi/_defconfig a
        stale local constant would still have produced."""
        with _MutatedMetadata() as mm:
            mm.sub("e1m_modules/v2n/supervisor-links.yaml",
                   "families:\n  - v2n\n  - v2n-m1\n",
                   "families:\n  - v2n\n")
            files = emit_zephyr_board("E1M-V2M101", "m33_sm", mm.root)
            claimed = {relpath.split("/", 1)[1] for relpath in files}
            self.assertNotIn("alp_e1m_v2m101_m33_sm-pinctrl.dtsi", claimed)
            self.assertNotIn(
                "alp_e1m_v2m101_m33_sm_r9a09g056n48gbg_cm33_defconfig", claimed)
            # The family-agnostic files (unaffected by the supervisor-links
            # families: list) still emit -- only the two files this list gates.
            self.assertIn("board.yml", claimed)
            # V2N101 (still declared) must be unaffected by dropping v2n-m1.
            v2n_files = emit_zephyr_board("E1M-V2N101", "m33_sm", mm.root)
            v2n_claimed = {relpath.split("/", 1)[1] for relpath in v2n_files}
            self.assertIn("alp_e1m_v2n101_m33_sm-pinctrl.dtsi", v2n_claimed)


class TestSupervisorLinksPinmuxCrossCheck(unittest.TestCase):
    """`scripts/validate_metadata.py::_check_supervisor_links_cross_refs`
    (#655) must actually go red on a (silicon_peripheral, silicon_pad)
    pair that metadata/pinmux/v2n.yaml doesn't carry -- a gate nobody
    proves red is not a gate."""

    def test_pair_absent_from_pinmux_v2n_is_a_hard_error(self) -> None:
        original_repo = validate_metadata_module.REPO
        try:
            with tempfile.TemporaryDirectory() as tmp:
                tmp_path = Path(tmp)
                validate_metadata_module.REPO = tmp_path
                (tmp_path / "metadata" / "pinmux").mkdir(parents=True)
                (tmp_path / "metadata" / "chips").mkdir(parents=True)
                # No "GD32_SPI.MOSI" / "P76" row at all -- the pair the
                # supervisor-links file below claims is unresolvable.
                (tmp_path / "metadata" / "pinmux" / "v2n.yaml").write_text(
                    "schemaVersion: pinmux-capability-v1\n"
                    "family: v2n\n"
                    'display_name: "test"\n'
                    "pads:\n"
                    '  - { e1m_pad: "TBD", e1m_function: "TBD", '
                    'owner: "renesas", silicon_peripheral: "SOME_OTHER", '
                    'silicon_pad: "P99" }\n',
                    encoding="utf-8",
                )
                (tmp_path / "metadata" / "chips" / "gd32g553.yaml").write_text(
                    "i2c:\n  default_address_7bit: 0x70\n", encoding="utf-8")
                sl_path = tmp_path / "supervisor-links.yaml"
                sl_path.write_text(
                    "schemaVersion: supervisor-links-v1\n"
                    "families: [v2n]\n"
                    "supervisor_links:\n"
                    "  gd32_spi:\n"
                    "    peripheral: GD32_SPI\n"
                    "    pins:\n"
                    '      - { silicon_peripheral: "GD32_SPI.MOSI", '
                    'silicon_pad: "P76", pfc_port: "PORT_07", pfc_pin: 6, '
                    'pfc_func: 1, evidence: "test" }\n'
                    '    gpio_chip_select: { silicon_peripheral: "GD32_SPI.CS0", '
                    'silicon_pad: "P97", gpio_node: gpio9, gpio_pin: 7, '
                    'active_low: true, evidence: "test" }\n'
                    "  brd_i2c:\n"
                    "    peer_address_7bit: 0x70\n"
                    "    pins: []\n"
                    "  console:\n"
                    "    pins: []\n",
                    encoding="utf-8",
                )
                failures = validate_metadata_module._check_supervisor_links_cross_refs(
                    [sl_path])
        finally:
            validate_metadata_module.REPO = original_repo

        self.assertTrue(
            failures,
            "a (silicon_peripheral, silicon_pad) pair absent from "
            "metadata/pinmux/v2n.yaml must be a hard error, not silently "
            "unvalidated")
        msg = failures[0][1][0]
        self.assertIn("GD32_SPI.MOSI", msg)
        self.assertIn("P76", msg)
        self.assertIn("0 owner", msg)

    def test_core_a55_on_a_matched_pad_is_a_hard_error(self) -> None:
        """A matched `metadata/pinmux/v2n.yaml` row carrying `core: "a55"`
        must fail: the conditional is `core is not None and core != "m33"`,
        and this exercises the `core is not None` half going red -- flipping
        it to `core is None` would leave this test green for the wrong
        reason (see `test_absent_core_key_stays_green` below for the other
        half)."""
        original_repo = validate_metadata_module.REPO
        try:
            with tempfile.TemporaryDirectory() as tmp:
                tmp_path = Path(tmp)
                validate_metadata_module.REPO = tmp_path
                (tmp_path / "metadata" / "pinmux").mkdir(parents=True)
                (tmp_path / "metadata" / "chips").mkdir(parents=True)
                # P76 resolves to exactly one owner="renesas" row, but that
                # row is core-owned by the a55, not the m33 this link needs.
                (tmp_path / "metadata" / "pinmux" / "v2n.yaml").write_text(
                    "schemaVersion: pinmux-capability-v1\n"
                    "family: v2n\n"
                    'display_name: "test"\n'
                    "pads:\n"
                    '  - { e1m_pad: "TBD", e1m_function: "TBD", '
                    'owner: "renesas", silicon_peripheral: "GD32_SPI.MOSI", '
                    'silicon_pad: "P76", core: "a55" }\n'
                    '  - { e1m_pad: "TBD", e1m_function: "TBD", '
                    'owner: "renesas", silicon_peripheral: "GD32_SPI.CS0", '
                    'silicon_pad: "P97", core: "m33" }\n',
                    encoding="utf-8",
                )
                (tmp_path / "metadata" / "chips" / "gd32g553.yaml").write_text(
                    "i2c:\n  default_address_7bit: 0x70\n", encoding="utf-8")
                sl_path = tmp_path / "supervisor-links.yaml"
                sl_path.write_text(
                    "schemaVersion: supervisor-links-v1\n"
                    "families: [v2n]\n"
                    "supervisor_links:\n"
                    "  gd32_spi:\n"
                    "    peripheral: GD32_SPI\n"
                    "    pins:\n"
                    '      - { silicon_peripheral: "GD32_SPI.MOSI", '
                    'silicon_pad: "P76", pfc_port: "PORT_07", pfc_pin: 6, '
                    'pfc_func: 1, evidence: "test" }\n'
                    '    gpio_chip_select: { silicon_peripheral: "GD32_SPI.CS0", '
                    'silicon_pad: "P97", gpio_node: gpio9, gpio_pin: 7, '
                    'active_low: true, evidence: "test" }\n'
                    "  brd_i2c:\n"
                    "    peer_address_7bit: 0x70\n"
                    "    pins: []\n"
                    "  console:\n"
                    "    pins: []\n",
                    encoding="utf-8",
                )
                failures = validate_metadata_module._check_supervisor_links_cross_refs(
                    [sl_path])
        finally:
            validate_metadata_module.REPO = original_repo

        self.assertTrue(
            failures,
            "a matched pad with core: \"a55\" must be a hard error -- "
            "this link needs core: \"m33\"")
        messages = failures[0][1]
        core_msg = next(m for m in messages if "GD32_SPI.MOSI" in m)
        self.assertIn("P76", core_msg)
        self.assertIn("'a55'", core_msg)
        self.assertIn('"m33"', core_msg)

    def test_absent_core_key_stays_green(self) -> None:
        """The real `UART0_TXD0` P50 / `UART0_RXD0` P51 shape
        (`metadata/pinmux/v2n.yaml:134-135`): a matched row with NO `core:`
        key at all must NOT fail -- only a row that carries a `core:` key
        other than "m33" may. This exercises the `core is not None` half
        staying green; flipping the condition to drop that guard (checking
        `core != "m33"` unconditionally) would fail this test."""
        original_repo = validate_metadata_module.REPO
        try:
            with tempfile.TemporaryDirectory() as tmp:
                tmp_path = Path(tmp)
                validate_metadata_module.REPO = tmp_path
                (tmp_path / "metadata" / "pinmux").mkdir(parents=True)
                (tmp_path / "metadata" / "chips").mkdir(parents=True)
                # No `core:` key on either row -- matches the real console
                # pads in metadata/pinmux/v2n.yaml.
                (tmp_path / "metadata" / "pinmux" / "v2n.yaml").write_text(
                    "schemaVersion: pinmux-capability-v1\n"
                    "family: v2n\n"
                    'display_name: "test"\n'
                    "pads:\n"
                    '  - { e1m_pad: "TBD", e1m_function: "TBD", '
                    'owner: "renesas", silicon_peripheral: "UART0_TXD0", '
                    'silicon_pad: "P50" }\n'
                    '  - { e1m_pad: "TBD", e1m_function: "TBD", '
                    'owner: "renesas", silicon_peripheral: "UART0_RXD0", '
                    'silicon_pad: "P51" }\n',
                    encoding="utf-8",
                )
                (tmp_path / "metadata" / "chips" / "gd32g553.yaml").write_text(
                    "i2c:\n  default_address_7bit: 0x70\n", encoding="utf-8")
                sl_path = tmp_path / "supervisor-links.yaml"
                sl_path.write_text(
                    "schemaVersion: supervisor-links-v1\n"
                    "families: [v2n]\n"
                    "supervisor_links:\n"
                    "  gd32_spi:\n"
                    "    peripheral: GD32_SPI\n"
                    "    pins: []\n"
                    "  brd_i2c:\n"
                    "    peer_address_7bit: 0x70\n"
                    "    pins: []\n"
                    "  console:\n"
                    "    pins:\n"
                    '      - { silicon_peripheral: "UART0_TXD0", '
                    'silicon_pad: "P50", pfc_port: "PORT_05", pfc_pin: 0, '
                    'pfc_func: 1, evidence: "test" }\n'
                    '      - { silicon_peripheral: "UART0_RXD0", '
                    'silicon_pad: "P51", pfc_port: "PORT_05", pfc_pin: 1, '
                    'pfc_func: 1, evidence: "test" }\n',
                    encoding="utf-8",
                )
                failures = validate_metadata_module._check_supervisor_links_cross_refs(
                    [sl_path])
        finally:
            validate_metadata_module.REPO = original_repo

        self.assertEqual(
            failures, [],
            "a matched pad with no core: key at all must stay green -- "
            "absence is not \"a55 by elimination\" (see "
            "metadata/e1m_modules/v2n/core-ownership.yaml)")


AEN801_PRESET = "e1m_modules/E1M-AEN801.yaml"
E8_SOC = "socs/alif/ensemble/e8.json"


class _MutatedMetadata:
    """Copy `metadata/` to a temp dir so a test can mutate one fact.

    These generators read maintainer-authored metadata, so the only way to
    exercise a refusal is to author a bad SoM preset / SoC JSON. Mutating
    a throwaway copy keeps the repo's own metadata (and therefore every
    other test in this file) untouched.
    """

    def __enter__(self) -> "_MutatedMetadata":
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name) / "metadata"
        shutil.copytree(METADATA_ROOT, self.root)
        return self

    def __exit__(self, *exc: object) -> None:
        self._tmp.cleanup()

    def sub(self, relpath: str, old: str, new: str) -> None:
        path = self.root / relpath
        text = path.read_text(encoding="utf-8")
        assert old in text, f"{old!r} not found in {relpath}"
        path.write_text(text.replace(old, new, 1), encoding="utf-8")

    def drop_lines(self, relpath: str, needle: str) -> None:
        path = self.root / relpath
        kept = [ln for ln in path.read_text(encoding="utf-8").split("\n")
                if needle not in ln]
        path.write_text("\n".join(kept), encoding="utf-8")

    def json_set(self, relpath: str, key: str, value: object) -> None:
        path = self.root / relpath
        spec = json.loads(path.read_text(encoding="utf-8"))
        spec[key] = value
        path.write_text(json.dumps(spec, indent=2) + "\n", encoding="utf-8")

    def json_del(self, relpath: str, key: str) -> None:
        path = self.root / relpath
        spec = json.loads(path.read_text(encoding="utf-8"))
        spec.pop(key, None)
        path.write_text(json.dumps(spec, indent=2) + "\n", encoding="utf-8")

    def stage_overlay(self, relpath: str) -> None:
        """Place a file at `self.root.parent / "zephyr" / "dts" / relpath`.

        `_aen_peripherals_dtsi()`'s vintage probe looks next to
        *metadata_root* (`self.root`), not at the real repo checkout
        (#1354) -- a test exercising that branch has to stage the overlay
        in THIS tmp tree, not rely on alp-sdk's own `zephyr/` directory.
        """
        path = self.root.parent / "zephyr" / "dts" / relpath
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text("/* test double, not a real overlay */\n",
                         encoding="utf-8")


class TestAen401OnModuleDtsi(unittest.TestCase):
    """The hand-written AEN401 board includes
    `alp_e1m_aen401_m55_hp-on-module.dtsi`: the BRD_I2C bus and the
    `alp,som-power` node for that SKU (#2876).  Its body must stay exactly what
    the generator emits for the E1M-AEN401 preset, so a change to
    on-module-links.yaml reaches this board too."""

    def test_aen401_on_module_dtsi_is_generator_output(self) -> None:
        import yaml
        links = gzb._load_aen_on_module_links(METADATA_ROOT)
        preset = yaml.safe_load(
            (METADATA_ROOT / "e1m_modules" / "E1M-AEN401.yaml").read_text(
                encoding="utf-8"))
        body = "\n".join(
            gzb._aen_brd_i2c_dts(links, "E4")
            + gzb._aen_e1m_i2c0_dts(links)
            + gzb._aen_som_power_dts(
                preset, gzb._load_aen_power_domains(METADATA_ROOT), links,
                gzb._load_aen_wired_lpgpio_pads(METADATA_ROOT)))
        committed = (BOARDS_ROOT / "e1m_aen401_m55_hp"
                     / "alp_e1m_aen401_m55_hp-on-module.dtsi").read_text(
                         encoding="utf-8")
        marker = "#include <zephyr/dt-bindings/gpio/gpio.h>\n\n"
        self.assertIn(marker, committed)
        self.assertEqual(committed.split(marker, 1)[1].rstrip("\n"),
                         body.rstrip("\n"),
                         "regenerate alp_e1m_aen401_m55_hp-on-module.dtsi "
                         "from scripts/gen_zephyr_board.py")


class TestAenHardwareFactsComeFromMetadata(unittest.TestCase):
    """Every SKU, part designator, pin name and base address in a generated
    AEN board tree must be transcribed from metadata, never inherited from
    a sibling SKU.

    The E8 facts used to be generator constants ("Alif Ensemble E8", the
    `<alif/ensemble_e8_peripherals.dtsi>` include, "P3_4/P3_5",
    `0x80000000`) applied to every `E1M-AEN*` SKU, so following the
    documented new-AEN-SKU procedure emitted an E3 board tree labelled E8,
    including the E8 peripherals overlay, at exit 0 with no warning.
    """

    def test_part_designator_is_read_from_the_soc_json(self) -> None:
        with _MutatedMetadata() as mm:
            mm.json_set(E8_SOC, "part", "E9")
            files = emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
            dts = next(v for k, v in files.items() if k.endswith(".dts"))
            kconfig = files["alp_e1m_aen801_m55_hp/Kconfig.defconfig"]
            pinctrl = files[
                "alp_e1m_aen801_m55_hp/alp_e1m_aen801_m55_hp-pinctrl.dtsi"]
        self.assertIn("(Alif Ensemble E9, AE822FA0E5597LS0)", dts)
        self.assertIn("upstream Alif E9 SoC", dts)
        self.assertIn("The Ensemble E9 RTSS-HP has CONFIG_NUM_IRQS=480", kconfig)
        self.assertIn("(Alif Ensemble E9)", pinctrl)
        # The SoC-JSON path in the generated-file banner and the peripherals
        # overlay name legitimately still say `e8` -- they are the file names,
        # not the part designator. Nothing else may. "AE822 DFP" pins the
        # CLASS this loop guards against (#1988): any string evidenced only
        # against the E8's own DFP must not survive onto a board mutated to
        # another part, not just the one instance already fixed below.
        for emitted in (dts, kconfig, pinctrl):
            self.assertNotIn("Ensemble E8", emitted)
            self.assertNotIn("Alif E8", emitted)
            self.assertNotIn("AE822 DFP", emitted)

    def test_watchdog_include_is_scoped_to_the_parts_it_was_checked_against(
            self) -> None:
        """`ensemble_rtss_{role}_wdog.dtsi` carries a watchdog address checked
        against the E4 and E8 DFPs only (#2877): an E8 board includes it, a
        board mutated to another part does not."""
        files = emit_zephyr_board("E1M-AEN801", "m55_he", METADATA_ROOT)
        dts = next(v for k, v in files.items() if k.endswith(".dts"))
        self.assertIn("#include <alif/ensemble_rtss_he_wdog.dtsi>", dts)
        with _MutatedMetadata() as mm:
            mm.json_set(E8_SOC, "part", "E9")
            files = emit_zephyr_board("E1M-AEN801", "m55_he", mm.root)
            dts = next(v for k, v in files.items() if k.endswith(".dts"))
        self.assertNotIn("_wdog.dtsi", dts)

    def test_soc_spec_cmsdk_watchdog_matches_the_board_devicetree(self) -> None:
        """`cores[].watchdog` restates the `wdog0` node for tools that read no
        devicetree (tan-cli#1754): every board that includes a
        `_wdog.dtsi` has the same base, size and clock in its SoC spec, and no
        spec declares a CMSDK watchdog that no board uses."""
        used: set[tuple[str, str]] = set()
        for dts in BOARDS_ROOT.glob("*/*.dts"):
            match = re.search(r"#include <alif/(ensemble_rtss_(he|hp)_wdog\.dtsi)>",
                              dts.read_text(encoding="utf-8"))
            if not match:
                continue
            node = (REPO / "zephyr/dts/alif" / match[1]).read_text(encoding="utf-8")
            base, size = re.search(r"reg = <(0x[0-9a-f]+) (0x[0-9a-f]+)>;", node).groups()
            clock = int(re.search(r"clock-frequency = <(\d+)>;", node)[1])
            self.assertIn('compatible = "arm,cmsdk-watchdog";', node)
            # alp_e1m_aen801_..._ae822fa0e5597ls0_rtss_he -> E8 (order code AE8..)
            part = "e" + re.search(r"_ae(\d)\d+f", dts.name)[1]
            core_id = f"m55_{match[2]}"
            soc = json.loads((METADATA_ROOT / f"socs/alif/ensemble/{part}.json")
                             .read_text(encoding="utf-8"))
            with self.subTest(board=dts.parent.name):
                self.assertEqual(
                    gzb._find_core(soc, core_id).get("watchdog"),
                    {"type": "arm-cmsdk-apb", "base": base, "size": size,
                     "counting_clock_hz": clock})
            used.add((part, core_id))
        declared = {
            (path.stem, core["id"])
            for path in (METADATA_ROOT / "socs/alif/ensemble").glob("*.json")
            for core in json.loads(path.read_text(encoding="utf-8"))["cores"]
            if core.get("watchdog", {}).get("type") == "arm-cmsdk-apb"
        }
        self.assertEqual(declared, used)

    def test_rtc_alarm_risk_is_scoped_to_the_part_it_was_evidenced_against(
            self) -> None:
        """`on_module_links.rtc_alarm.risk` is a per-part map, keyed by the
        SoC's own `part` designator -- its only entry (`E8`) is evidenced
        against the AE822 DFP alone, so a board tree for any OTHER part must
        not carry that sentence (#1988).  Mutating `part` to `E4` is the
        narrowest stand-in for onboarding E1M-AEN401 down this same emit
        path (real E1M-AEN401 is refused earlier for lacking
        `zephyr_peripherals_dtsi` -- see NOT_EMITTABLE above)."""
        with _MutatedMetadata() as mm:
            mm.json_set(E8_SOC, "part", "E4")
            files = emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
            dts = next(v for k, v in files.items() if k.endswith(".dts"))
        self.assertNotIn("AE822 DFP", dts)
        self.assertNotIn("LPGPIO_CTRL_n", dts)
        # The genuine, unmutated E8 board must still carry the paragraph --
        # this is the byte-parity case the suite pins elsewhere, restated
        # here so a broken lookup (e.g. dropping the risk map entirely)
        # can't pass this test by omitting the sentence for everyone.
        real_files = emit_zephyr_board("E1M-AEN801", "m55_hp", METADATA_ROOT)
        real_dts = next(v for k, v in real_files.items() if k.endswith(".dts"))
        self.assertIn("AE822 DFP", real_dts)
        self.assertIn("LPGPIO_CTRL_n", real_dts)

    def test_rtc_alarm_risk_must_be_a_part_keyed_map(self) -> None:
        """`_load_aen_on_module_links()` shape-checks `rtc_alarm.risk` the
        same way it already shape-checks `brd_i2c` / `rtc_alarm` themselves
        (#1988): reverting the YAML to the pre-#1988 flat-string form must
        raise the same `ZephyrBoardEmitError`, naming the file, rather than
        an uncaught `AttributeError` from the `.get(part)` lookup deep in
        `_aen_brd_i2c_dts()`."""
        with _MutatedMetadata() as mm:
            mm.sub(
                "e1m_modules/aen/on-module-links.yaml",
                "    risk:\n      E8: >-\n",
                "    risk: >-\n")
            with self.assertRaises(ZephyrBoardEmitError) as ctx:
                emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
        self.assertIn("on-module-links.yaml", str(ctx.exception))
        self.assertIn("rtc_alarm.risk", str(ctx.exception))

    def test_e1m_i2c0_bench_validation_is_scoped_to_the_part_it_was_measured_on(
            self) -> None:
        """`on_module_links.e1m_i2c0.bench_validation` is a per-part map,
        same pattern as `rtc_alarm.risk` (#1988) -- its only entry (`E8`) is
        evidenced against an E8 bench run, so a board tree for any OTHER
        part must say so instead of inheriting the E8 citation unqualified
        (#2046).  Unlike `rtc_alarm.risk`, the citation itself must still
        appear (not be silently dropped) because the emitted pad VALUE is
        unchanged and correct for every part -- only the claim of WHICH
        part it was bench-validated on must not overreach."""
        with _MutatedMetadata() as mm:
            mm.json_set(E8_SOC, "part", "E3")
            files = emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
            pinctrl = files[
                "alp_e1m_aen801_m55_hp/alp_e1m_aen801_m55_hp-pinctrl.dtsi"]
        # Comment prose is reflowed to house-style width, so match on text
        # with the `\n\t * ` line-continuation markers collapsed out rather
        # than a literal substring that could straddle a wrapped line break.
        flat = " ".join(
            re.sub(r"\n\s*\*\s?", " ", pinctrl).split())
        self.assertIn("bench-validated ONLY on the E8", flat)
        self.assertIn("NOT been", flat)
        self.assertIn("independently repeated on the E3", flat)
        # Still bias-pull-down: #2046 is explicit that the emitted pad VALUE
        # never changes on the strength of either part-scoping or either
        # pull-direction reading.
        self.assertIn("bias-pull-down;", pinctrl)
        self.assertNotIn("Ensemble E8", pinctrl)
        self.assertNotIn("Alif E8", pinctrl)

        # The genuine, unmutated E8 board must still cite its own bench run
        # plainly, without the "NOT been independently repeated" hedge.
        real_files = emit_zephyr_board("E1M-AEN801", "m55_hp", METADATA_ROOT)
        real_pinctrl = real_files[
            "alp_e1m_aen801_m55_hp/alp_e1m_aen801_m55_hp-pinctrl.dtsi"]
        self.assertIn(
            "input-enable + bias-pull-down: bench-validated 2026-06-15 on "
            "the E8,", real_pinctrl)
        self.assertNotIn("bench-validated ONLY on the E8", real_pinctrl)

    def test_e1m_i2c0_bench_validation_must_be_a_part_keyed_map(self) -> None:
        """`_load_aen_on_module_links()` shape-checks
        `e1m_i2c0.bench_validation` the same way it already shape-checks
        `rtc_alarm.risk` (#1988, #2046): reverting the YAML to a flat-string
        form must raise `ZephyrBoardEmitError`, naming the file, rather than
        an uncaught `AttributeError` from the `.get(part)` lookup deep in
        `_aen_e1m_i2c0_pinctrl_group()`."""
        with _MutatedMetadata() as mm:
            mm.sub(
                "e1m_modules/aen/on-module-links.yaml",
                "    bench_validation:\n      E8: >-\n",
                "    bench_validation: >-\n")
            with self.assertRaises(ZephyrBoardEmitError) as ctx:
                emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
        self.assertIn("on-module-links.yaml", str(ctx.exception))
        self.assertIn("e1m_i2c0.bench_validation", str(ctx.exception))

    def test_peripherals_overlay_is_read_from_the_soc_json(self) -> None:
        with _MutatedMetadata() as mm:
            mm.json_set(E8_SOC, "zephyr_peripherals_dtsi",
                        "alif/ensemble_e9_peripherals.dtsi")
            files = emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
            dts = next(v for k, v in files.items() if k.endswith(".dts"))
        self.assertIn("#include <alif/ensemble_e9_peripherals.dtsi>", dts)

    def test_soc_without_a_peripherals_overlay_is_refused(self) -> None:
        """A non-E8 Ensemble part must not silently inherit the E8's
        overlay: the E8 declares `ethosu85`, an E3 has 2x U55 and no U85.

        `ref` is mutated off `alif:ensemble:e8` too so this exercises the
        genuine authoring-gap message -- with `ref` left at E8 this is the
        VINTAGE shape instead, covered by
        `test_e8_missing_the_key_names_the_alp_sdk_vintage_not_the_som`
        below (#1354)."""
        with _MutatedMetadata() as mm:
            mm.json_del(E8_SOC, "zephyr_peripherals_dtsi")
            mm.json_set(E8_SOC, "ref", "alif:ensemble:e9")
            # Stage the E8 overlay too: in every real checkout it IS present
            # beside metadata/, so this must be refused on `ref != e8` alone,
            # not merely because no overlay happens to exist in this tmp
            # tree -- without this, deleting the `ref` check leaves the
            # suite green for the wrong reason (#1354 review round 2).
            mm.stage_overlay("alif/ensemble_e8_peripherals.dtsi")
            with self.assertRaises(ZephyrBoardEmitError) as ctx:
                emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
        self.assertIn("zephyr_peripherals_dtsi", str(ctx.exception))
        self.assertIn("alif:ensemble:e9", str(ctx.exception))

    def test_e8_missing_the_key_names_the_alp_sdk_vintage_not_the_som(self) -> None:
        """#1352 added `zephyr_peripherals_dtsi` after the E8 overlay file
        (`zephyr/dts/alif/ensemble_e8_peripherals.dtsi`) already shipped, so
        every real checkout that has the field also has the file -- the old
        message ("Add the overlay ... before generating this board") told an
        E8 user on an old-but-real checkout to hand-author a 64+ KiB file
        that was already sitting in their own tree (#1354).

        The overlay is staged in THIS tmp tree (`mm.stage_overlay`), not
        read off alp-sdk's own `zephyr/` directory -- the probe judges the
        *metadata_root*'s tree, so a bare `json_del` here (with no overlay
        anywhere under `mm.root.parent`) must NOT be enough to trip the
        vintage branch; see
        `test_e8_missing_the_key_and_no_overlay_gets_the_authoring_message`
        below for that half."""
        with _MutatedMetadata() as mm:
            mm.json_del(E8_SOC, "zephyr_peripherals_dtsi")
            mm.stage_overlay("alif/ensemble_e8_peripherals.dtsi")
            with self.assertRaises(ZephyrBoardEmitError) as ctx:
                emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
        message = str(ctx.exception)
        self.assertIn(
            "this alp-sdk predates the per-SoC peripherals-overlay "
            "declaration", message)
        self.assertIn("alp-sdk#1352", message)
        self.assertIn("upgrade alp-sdk", message)
        self.assertIn("v0.16.0-rc1", message)
        self.assertNotIn("Add the overlay under zephyr/dts/alif/", message)

    def test_e8_missing_the_key_and_no_overlay_gets_the_authoring_message(
            self) -> None:
        """Same missing key as above, but with no overlay staged anywhere
        under `mm.root.parent` -- the `.is_file()` half of the vintage
        guard must still gate on it, not fire on `ref` alone.  Mutating
        that half away (`if soc_spec.get("ref") == "alif:ensemble:e8":`)
        left this branch's test suite fully green before this test existed
        (#1354 review)."""
        with _MutatedMetadata() as mm:
            mm.json_del(E8_SOC, "zephyr_peripherals_dtsi")
            with self.assertRaises(ZephyrBoardEmitError) as ctx:
                emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
        message = str(ctx.exception)
        self.assertIn("Add the overlay under zephyr/dts/alif/", message)
        self.assertNotIn("this alp-sdk predates", message)

    def test_console_pads_in_the_defconfig_come_from_the_pinmux(self) -> None:
        """The `_defconfig` console comment used to hardcode the AEN801
        pads `P3_4/P3_5` while the sibling .dts derived them."""
        with _MutatedMetadata() as mm:
            mm.sub("pinmux/aen.yaml",
                   'silicon_peripheral: "UART5_RX_A", silicon_pad: "P3_4"',
                   'silicon_peripheral: "UART5_RX_A", silicon_pad: "P7_0"')
            mm.sub("pinmux/aen.yaml",
                   'silicon_peripheral: "UART5_TX_A", silicon_pad: "P3_5"',
                   'silicon_peripheral: "UART5_TX_A", silicon_pad: "P7_1"')
            files = emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
            defconfig = files[
                "alp_e1m_aen801_m55_hp/"
                "alp_e1m_aen801_m55_hp_ae822fa0e5597ls0_rtss_hp_defconfig"]
        self.assertIn('(E1M edge "UART0", P7_0/P7_1)', defconfig)
        self.assertNotIn("P3_4", defconfig)

    # Anchors for the two `_MutatedMetadata.sub()` calls below -- the real,
    # unmutated E1M-AEN801.yaml text for the ospi0/hyperram `chip:` +
    # `assembled:` pair, kept in one place so all four tests below share it.
    _OSPI0_BLOCK = (
        "      chip:           IS25WX256-JHLE      # ISSI xSPI NOR, "
        "U10 footprint (same part E1M-AEN803 fits, #2041)\n"
        "      # NOT populated on this SKU.  E1M-AEN803 is the SKU "
        "that fits both external\n"
        "      # memories; E1M-AEN801 fits neither and runs from "
        "the SoC's on-die MRAM.\n"
        "      # The footprint exists on the shared PCB -- see the "
        "R2 netlist -- which is\n"
        "      # why the part is still described here.\n"
        "      assembled:      false")
    _HYPERRAM_BLOCK = (
        "    chip:           S80KS5122GABHM02  # Infineon/Cypress HyperRAM, "
        "U9 footprint (same part E1M-AEN803 fits, #2041)\n"
        "    # NOT populated on this SKU -- see the ospi0 note above.  "
        "This key is\n"
        "    # load-bearing: `assembled` defaults to TRUE, so omitting it "
        "made every\n"
        "    # consumer treat the HyperRAM as fitted, and the boot banner "
        "advertised\n"
        "    # 256 Mbit of external RAM on a module that has none.\n"
        "    assembled:      false")

    def test_ospi0_storage_banner_names_are_read_from_the_som_preset(self) -> None:
        """The boot/storage banner's OSPI0 NOR + HyperRAM part names used to
        be generator constants (Macronix `MX25UM25645` + Winbond `W958D8NB`)
        applied to every AEN SKU -- #2062: E1M-AEN803 fits the same U10/U9
        footprint with a different, measured part (ISSI NOR, Infineon/
        Cypress HyperRAM). The real, unmutated E1M-AEN801 board must name
        its own preset's parts, not the old hardcoded ones, say NOT
        populated (its real `assembled: false` state on BOTH devices), and
        the MRAM-partition-map comment further down must say the same thing
        -- not the old, separately-hardcoded "not populated on this batch"
        that could (and did) disagree with the banner above it."""
        files = emit_zephyr_board("E1M-AEN801", "m55_hp", METADATA_ROOT)
        dts = next(v for k, v in files.items() if k.endswith(".dts"))
        # Comment prose is reflowed to house-style width, so match on text
        # with the `\n *  ` line-continuation markers collapsed out.
        flat = " ".join(re.sub(r"\n\s*\*\s?", " ", dts).split())
        self.assertIn("IS25WX256-JHLE", flat)
        self.assertIn("S80KS5122GABHM02", flat)
        self.assertIn(
            "OSPI0 NOR (IS25WX256-JHLE) + HyperRAM (S80KS5122GABHM02) are "
            "not populated, so there is no external XIP / flash device",
            flat)
        self.assertIn(
            "MRAM-only: OSPI0 NOR (IS25WX256-JHLE) + HyperRAM "
            "(S80KS5122GABHM02) are not populated, so boot", flat)
        self.assertNotIn("not populated on this batch", flat)
        self.assertNotIn("MX25UM25645", flat)
        self.assertNotIn("W958D8NB", flat)

    def test_ospi0_storage_banner_reflects_a_populated_preset(self) -> None:
        """A SoM preset that DOES populate OSPI0 must get banner prose
        (and the MRAM-partition-map comment) that says so, naming whatever
        parts its own preset declares for BOTH devices independently --
        mutating only `ospi0` (leaving `hyperram`'s real chip: string
        untouched) would let a hardcoded HyperRAM name pass this test
        unnoticed, which is exactly the shape of bug this fix exists for
        (mutated off E1M-AEN801, since no shipped SKU with a real board
        tree populates it today)."""
        with _MutatedMetadata() as mm:
            mm.sub("e1m_modules/E1M-AEN801.yaml", self._OSPI0_BLOCK,
                    "      chip:           TEST-NOR-PART\n"
                    "      assembled:      true")
            mm.sub("e1m_modules/E1M-AEN801.yaml", self._HYPERRAM_BLOCK,
                    "    chip:           TEST-RAM-PART\n"
                    "    assembled:      true")
            files = emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
            dts = next(v for k, v in files.items() if k.endswith(".dts"))
        flat = " ".join(re.sub(r"\n\s*\*\s?", " ", dts).split())
        self.assertIn("TEST-NOR-PART", flat)
        self.assertIn("TEST-RAM-PART", flat)
        # #2062 review round 3: a true die-level fact ("OSPI_XIP_SER does
        # not exist") does not prove XIP is impossible here -- Alif's own
        # ospi_psram_xip.c still calls aes_enable_xip() under that same
        # guard.  The real, non-overreaching reason: hal_alif's OWN XIP
        # enable path targets that absent register, and flash_ospi_alif.c's
        # flash_driver_api (#915) never calls it -- true regardless of
        # silicon capability.
        self.assertIn(
            "OSPI0 NOR (TEST-NOR-PART) + HyperRAM (TEST-RAM-PART) are "
            "populated; neither is used for XIP boot here (hal_alif's "
            "alif_hal_ospi_xip_enable() targets the XIP_SER register, "
            "absent on this die, and flash_ospi_alif.c's flash_driver_api "
            "never calls it -- #915)", flat)
        self.assertIn(
            "MRAM-only regardless: OSPI0 NOR (TEST-NOR-PART) + HyperRAM "
            "(TEST-RAM-PART) are populated; hal_alif's "
            "alif_hal_ospi_xip_enable() targets the XIP_SER register, "
            "absent on this die, and flash_ospi_alif.c's flash_driver_api "
            "never calls it -- #915", flat)
        self.assertNotIn("not populated", flat)
        # The die-level fact must never stand alone as the "why" -- if a
        # future edit reintroduces "so" right after it, this is the wrong
        # conclusion the fact alone does not support (round 3 finding).
        self.assertNotIn("does not exist on this die -- so", flat)
        self.assertNotIn("XIP_SER does not exist on this die, so", flat)

    def test_ospi0_storage_banner_describes_mixed_population_per_device(
            self) -> None:
        """NOR populated, HyperRAM not -- issue #2062 review round 2: a
        naive `bool(ospi0.assembled) or bool(hyperram.assembled)` printed
        "OSPI0 NOR + HyperRAM are populated" for this case, false for the
        HyperRAM half.  Each device must be described on its own instead
        of merged into one shared verb once they disagree, and (round 4)
        the XIP sentence must say "the populated device is not used" --
        not "neither", which implies both declared devices agree when
        only one of the two actually does."""
        with _MutatedMetadata() as mm:
            mm.sub("e1m_modules/E1M-AEN801.yaml", self._OSPI0_BLOCK,
                    "      chip:           TEST-NOR-PART\n"
                    "      assembled:      true")
            files = emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
            dts = next(v for k, v in files.items() if k.endswith(".dts"))
        flat = " ".join(re.sub(r"\n\s*\*\s?", " ", dts).split())
        self.assertIn(
            "OSPI0 NOR (TEST-NOR-PART) is populated; HyperRAM "
            "(S80KS5122GABHM02) is not populated; the populated device is "
            "not used for XIP boot here", flat)
        self.assertNotIn("NOR + HyperRAM are populated", flat)
        self.assertNotIn("neither is used", flat)

    def test_ospi0_storage_banner_describes_bom_optional(self) -> None:
        """`assembled: "optional"` (the real state of every
        E1M-AEN{301,401,501,601,701} preset, per changelog.d/2062.md) is
        Python-truthy -- `bool("optional")` -- so a naive check printed
        "are populated on this SKU" for the exact BOM question that field
        exists to leave open.  Mutated off E1M-AEN801 because every SKU
        that carries `"optional"` for real fails earlier in
        `emit_zephyr_board()` (see NOT_EMITTABLE) and so can't reach this
        code any other way today.

        Round 2 finding: "BOM-optional, not assumed populated" followed
        by an unqualified "there is no external XIP / flash device"
        contradicts itself -- a BOM-optional part MAY be fitted.  The
        sentence must hedge with "assumed" on both halves."""
        with _MutatedMetadata() as mm:
            mm.sub("e1m_modules/E1M-AEN801.yaml", self._OSPI0_BLOCK,
                    "      chip:           TEST-NOR-PART\n"
                    "      assembled:      optional")
            mm.sub("e1m_modules/E1M-AEN801.yaml", self._HYPERRAM_BLOCK,
                    "    chip:           TEST-RAM-PART\n"
                    "    assembled:      optional")
            files = emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
            dts = next(v for k, v in files.items() if k.endswith(".dts"))
        flat = " ".join(re.sub(r"\n\s*\*\s?", " ", dts).split())
        self.assertIn(
            "OSPI0 NOR (TEST-NOR-PART) + HyperRAM (TEST-RAM-PART) are "
            "BOM-optional, not assumed populated, so no external XIP / "
            "flash device is assumed", flat)
        self.assertNotIn("are populated", flat)
        self.assertNotIn("there is no external XIP / flash device;", flat)

    def test_ospi0_storage_banner_assembled_key_absent_reads_as_populated(
            self) -> None:
        """A DECLARED device block with no `assembled:` key at all reads
        as populated (schema default `true`) -- distinct from an entirely
        ABSENT block (next test), which must NOT.  Mutation-checked:
        changing `dev.get("assembled", True)` to `dev.get("assembled")`
        turns this test red (the key-absent NOR would read as
        `not_populated` instead); restoring makes it green again."""
        with _MutatedMetadata() as mm:
            mm.sub("e1m_modules/E1M-AEN801.yaml", self._OSPI0_BLOCK,
                    "      chip:           TEST-NOR-PART")
            files = emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
            dts = next(v for k, v in files.items() if k.endswith(".dts"))
        flat = " ".join(re.sub(r"\n\s*\*\s?", " ", dts).split())
        self.assertIn("OSPI0 NOR (TEST-NOR-PART) is populated", flat)

    def test_ospi0_storage_banner_chip_tbd_prints_no_part_name(self) -> None:
        """`chip: TBD` on an otherwise-populated device must not print a
        literal "(TBD)" part name.  Mutation-checked: deleting the
        `is_tbd()` guard (`if not chip or is_tbd(chip): chip = None`)
        turns this test red ("(TBD)" would appear); restoring makes it
        green again."""
        with _MutatedMetadata() as mm:
            mm.sub("e1m_modules/E1M-AEN801.yaml", self._OSPI0_BLOCK,
                    "      chip:           TBD\n"
                    "      assembled:      true")
            files = emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
            dts = next(v for k, v in files.items() if k.endswith(".dts"))
        flat = " ".join(re.sub(r"\n\s*\*\s?", " ", dts).split())
        self.assertIn("OSPI0 NOR is populated", flat)
        self.assertNotIn("(TBD)", flat)

    def test_ospi0_storage_banner_omits_an_undeclared_device_block(self) -> None:
        """The schema only requires `on_module.silicon` -- omitting
        `hyperram:` (or `ospi_memories:`) entirely is valid, and is a
        DIFFERENT fact from a declared-but-key-omitted block: the old
        code's `on_module.get("hyperram") or {}` collapsed both to `{}`,
        so an undeclared HyperRAM hit the same `assembled` default as a
        declared-with-omitted-key one and was printed as "populated"
        (round 4).  An undeclared device must be left out of the clause
        entirely -- never named "not populated" either, since there is no
        declared device to describe.  Mutation-checked: reverting
        `hyperram = on_module.get("hyperram")` to `... or {}` turns this
        test red ("HyperRAM is populated" would appear); restoring makes
        it green again."""
        with _MutatedMetadata() as mm:
            mm.sub("e1m_modules/E1M-AEN801.yaml", self._OSPI0_BLOCK,
                    "      chip:           TEST-NOR-PART\n"
                    "      assembled:      true")
            mm.sub(
                "e1m_modules/E1M-AEN801.yaml",
                "  # External HyperRAM -- volatile XIP / scratch RAM, "
                "separate from the\n"
                "  # NOR flash above.  Shares the OSPI0 octal controller "
                "with the flash,\n"
                "  # separated only by chip-select (HyperRAM = CS0, NOR = "
                "CS1).\n"
                "  hyperram:\n"
                f"{self._HYPERRAM_BLOCK}\n"
                "    capacity_mbit:  512             # 512 Mbit (64 MiB) "
                "-- the part, if fitted\n"
                "    interface:      ospi0\n"
                "    chip_select:    0                 # OSPI0 CS0 -- U9 "
                "-> OSPI0_SS0 per the R2 netlist\n",
                "")
            files = emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
            dts = next(v for k, v in files.items() if k.endswith(".dts"))
        flat = " ".join(re.sub(r"\n\s*\*\s?", " ", dts).split())
        self.assertIn("OSPI0 NOR (TEST-NOR-PART) is populated", flat)
        self.assertNotIn("HyperRAM", flat)
        self.assertNotIn("not populated", flat)


class TestAenMemoryMapValidation(unittest.TestCase):
    """The disjoint-slot0 branch copies `base` / `size_kib` straight out of
    the SoM preset into a `partition@` node.  Every way that can go wrong
    must raise, not emit."""

    def test_missing_atoc_names_the_alp_sdk_vintage_not_the_som(self) -> None:
        """An alp-sdk checkout from before #1289 has an otherwise-complete
        `memory_map:` and no `atoc`.  The old message ("memory_map is
        missing an integer-`base` region named 'atoc'") read as a defect in
        the consumer's own SoM metadata, sending them to a `board.yaml` and
        a preset that are both fine."""
        with _MutatedMetadata() as mm:
            mm.drop_lines(AEN801_PRESET, "name: atoc")
            mm.sub(AEN801_PRESET,
                   "name: storage,   base: 0x80560000, size_kib: 96",
                   "name: storage,   base: 0x80560000, size_kib: 128")
            with self.assertRaises(ZephyrBoardEmitError) as ctx:
                emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
        message = str(ctx.exception)
        self.assertIn("this alp-sdk predates the SE-owned ATOC reservation", message)
        self.assertIn("alp-sdk#1289", message)
        self.assertIn("upgrade alp-sdk", message)
        self.assertIn("v0.16.0", message)

    def test_missing_non_atoc_region_still_reads_as_an_authoring_gap(self) -> None:
        with _MutatedMetadata() as mm:
            mm.drop_lines(AEN801_PRESET, "name: reserved")
            with self.assertRaises(ZephyrBoardEmitError) as ctx:
                emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
        message = str(ctx.exception)
        self.assertIn("'reserved'", message)
        self.assertNotIn("predates", message)

    def test_half_authored_slot0_map_raises_instead_of_overlaying_the_sibling(self) -> None:
        """Dropping only `hp_slot0` used to fall back to the stock
        symmetric layout, putting `slot0_partition@10000` exactly on top of
        the `he_slot0` window the same file still declares -- silently
        undoing #1069."""
        with _MutatedMetadata() as mm:
            mm.drop_lines(AEN801_PRESET, "name: hp_slot0")
            with self.assertRaises(ZephyrBoardEmitError) as ctx:
                emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
        message = str(ctx.exception)
        self.assertIn("'hp_slot0'", message)
        self.assertIn("#1069", message)

    def test_partition_outside_the_flash_node_raises(self) -> None:
        with _MutatedMetadata() as mm:
            mm.sub(AEN801_PRESET,
                   "name: storage,   base: 0x80560000, size_kib: 96",
                   "name: storage,   base: 0x80560000, size_kib: 2048")
            with self.assertRaises(ZephyrBoardEmitError) as ctx:
                emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
        self.assertIn("outside the 5632 KiB App MRAM window", str(ctx.exception))

    def test_overlapping_regions_raise(self) -> None:
        with _MutatedMetadata() as mm:
            mm.sub(AEN801_PRESET,
                   "name: hp_slot0,  base: 0x802b0000",
                   "name: hp_slot0,  base: 0x802a0000")
            with self.assertRaises(ZephyrBoardEmitError) as ctx:
                emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
        self.assertIn("overlap", str(ctx.exception))

    def test_whole_device_alias_does_not_overlap_its_own_partitions(self) -> None:
        """`mram_main` deliberately spans the same 5632 KiB window that
        `mcuboot`/`he_slot0`/`hp_slot0`/`reserved`/`storage`/`atoc`
        subdivide (#2073) -- its `base` resolves to a real address
        (#2053) and must NOT be reported as overlapping every region
        inside it. `alp_orchestrate.aperture.classify_region()` already
        carries this exact "extent == aperture exactly" exception; this
        pins that `_aen_check_map_overlaps()` agrees with it instead of
        refusing the very shape the SoM presets declare on purpose."""
        with _MutatedMetadata() as mm:
            files = emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
        self.assertIn("alp_e1m_aen801_m55_hp/board.yml", files)

    def test_whole_device_alias_exception_does_not_swallow_a_real_overlap(self) -> None:
        """The whole-device-alias exception must be narrow: a genuine
        overlap between two ordinary partitions is still refused even
        while `mram_main` (also spanning the whole window, resolved
        since #2053) sits in the same `memory_map:`."""
        with _MutatedMetadata() as mm:
            mm.sub(AEN801_PRESET,
                   "name: hp_slot0,  base: 0x802b0000",
                   "name: hp_slot0,  base: 0x802a0000")
            with self.assertRaises(ZephyrBoardEmitError) as ctx:
                emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
        self.assertIn("overlap", str(ctx.exception))

    def test_two_whole_device_aliases_raise_instead_of_going_uncompared(self) -> None:
        """The whole-device-alias exclusion drops matching rows from the
        pairwise overlap comparison entirely -- so two rows that BOTH
        match the aperture exactly would otherwise never be compared
        against each other at all, silently accepting a duplicate alias.
        `classify_region()` would call both `flash`, so neither becomes
        an IPC carve-out target either way, but a duplicate whole-device
        alias is still a bad input and must be refused, not passed
        through quietly (review of #2073)."""
        with _MutatedMetadata() as mm:
            mm.sub(
                AEN801_PRESET,
                "- { name: mram_main, base: 0x80000000, size_kib: 5632, "
                "accessible_from: [a32_cluster, m55_he, m55_hp], "
                "cacheable: true, write_authority: composite }",
                "- { name: mram_main, base: 0x80000000, size_kib: 5632, "
                "accessible_from: [a32_cluster, m55_he, m55_hp], "
                "cacheable: true, write_authority: composite }\n"
                "  - { name: mram_dup,  base: 0x80000000, size_kib: 5632, "
                "accessible_from: [a32_cluster, m55_he, m55_hp], "
                "cacheable: true, write_authority: customer_runtime }")
            with self.assertRaises(ZephyrBoardEmitError) as ctx:
                emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
        message = str(ctx.exception)
        self.assertIn("'mram_main'", message)
        self.assertIn("'mram_dup'", message)
        self.assertIn("only one whole-device alias", message)

    def test_same_base_smaller_size_is_not_a_whole_device_alias(self) -> None:
        """A region flush with the aperture's low edge but one KiB short
        of its full extent is a genuine (mis-sized) partition, not the
        whole-device alias -- it must still overlap `mcuboot` at the
        same base and be refused. This is the one test that still
        catches a predicate loosened to `lo == full_lo` alone (dropping
        the `hi == full_hi` half) IF the duplicate-whole-device-alias
        guard above is ever removed -- today that loosening also makes
        `mcuboot` match as a second "alias", so the duplicate-alias
        refusal fires first and two other tests in this class go red
        too; this test is what still fails on the loosening alone
        (review of #2073)."""
        with _MutatedMetadata() as mm:
            mm.sub(AEN801_PRESET,
                   "name: mram_main, base: 0x80000000, size_kib: 5632",
                   "name: mram_main, base: 0x80000000, size_kib: 5631")
            with self.assertRaises(ZephyrBoardEmitError) as ctx:
                emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
        self.assertIn("overlap", str(ctx.exception))

    def test_mcuboot_off_the_mram_base_raises(self) -> None:
        """`mcuboot`'s base anchors the soc-nv-flash child's offset-0
        origin, but the child's own address was a hardcoded 0x80000000:
        a shifted map emitted every partition 32 KiB below its declared
        physical address, and the `.dts` and `_defconfig` disagreed."""
        with _MutatedMetadata() as mm:
            for base in (0x80000000, 0x80010000, 0x802B0000, 0x80550000,
                         0x80560000, 0x80578000):
                mm.sub(AEN801_PRESET, f"base: 0x{base:08x}",
                       f"base: 0x{base + 0x8000:08x}")
            with self.assertRaises(ZephyrBoardEmitError) as ctx:
                emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
        message = str(ctx.exception)
        self.assertIn("anchors 'mcuboot' at 0x80008000", message)
        self.assertIn("0x80000000", message)


class TestSiliconVariantResolution(unittest.TestCase):
    def test_declared_variant_naming_no_order_code_raises(self) -> None:
        """A declared `silicon_variant:` is authoritative; falling through
        to the `alp_module_skus` reverse lookup emitted a whole board tree
        named after a part number the preset does not declare."""
        with _MutatedMetadata() as mm:
            mm.sub(AEN801_PRESET, "silicon_variant: AE822FA0E5597LS0",
                   "silicon_variant: AE822FA0E5597LSO")
            with self.assertRaises(ZephyrBoardEmitError) as ctx:
                emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
        message = str(ctx.exception)
        self.assertIn("AE822FA0E5597LSO", message)
        self.assertIn("AE822FA0E5597LS0", message)

    def test_tbd_variant_still_falls_back_to_the_reverse_lookup(self) -> None:
        with _MutatedMetadata() as mm:
            mm.sub(AEN801_PRESET, "silicon_variant: AE822FA0E5597LS0",
                   "silicon_variant: TBD")
            files = emit_zephyr_board("E1M-AEN801", "m55_hp", mm.root)
        self.assertIn("    - name: ae822fa0e5597ls0\n",
                      files["alp_e1m_aen801_m55_hp/board.yml"])


class TestLoadSocSpecFailureShape(unittest.TestCase):
    """`_load_soc_spec()` migrated onto resolve_soc_path() (issue #1004);
    pins the ZephyrBoardEmitError shape that migration promised to keep."""

    def test_rejects_malformed_silicon_ref(self) -> None:
        with self.assertRaises(ZephyrBoardEmitError) as ctx:
            _load_soc_spec({"sku": "E1M-TEST", "silicon": "acme:widget"}, METADATA_ROOT)
        self.assertEqual(
            str(ctx.exception), "silicon ref 'acme:widget' is not a triple-colon string")


_UART3_PINCTRL_BLOCK = (
    "\tpinctrl_uart3: pinctrl_uart3 {\n"
    "\t\tgroup0 {\n\t\t\tpinmux = <PIN_P1_2__UART3_RX_A>;\n"
    "\t\t\tinput-enable;\n\t\t};\n\n"
    "\t\tgroup1 {\n\t\t\tpinmux = <PIN_P1_3__UART3_TX_A>;\n\t\t};\n"
    "\t};\n\n")
_UART3_DTS_BLOCK = (
    "/* E1M UART1 (routed in board.yaml): Alif UART3. */\n"
    "&uart3 {\n\tstatus = \"okay\";\n\tpinctrl-0 = <&pinctrl_uart3>;\n"
    "\tpinctrl-names = \"default\";\n};\n\n"
    "/ {\n\taliases {\n\t\talp-uart1 = &uart3;\n\t};\n};\n\n")


class TestZephyrBoardCli(unittest.TestCase):
    """`scripts/alp_project.py --emit zephyr-board` writes the board
    directory the docs describe."""

    def test_cli_writes_full_aen_he_tree(self) -> None:
        import tempfile

        board_yaml = REPO / "examples" / "aen" / "aen-analog-validate" / "board.yaml"
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp) / "alp_e1m_aen801_m55_he"
            result = subprocess.run(
                [sys.executable, str(REPO / "scripts" / "alp_project.py"),
                 "--input", str(board_yaml),
                 "--core", "m55_he",
                 "--emit", "zephyr-board",
                 "--output", str(out_dir)],
                cwd=REPO, capture_output=True, text=True, encoding="utf-8",
                env={**os.environ, "PYTHONIOENCODING": "utf-8"},
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            committed_dir = BOARDS_ROOT / "e1m_aen801_m55_he"
            seen: set[str] = set()
            for committed_file in committed_dir.iterdir():
                if committed_file.name in HAND_MAINTAINED:
                    continue
                generated_file = out_dir / committed_file.name
                self.assertTrue(generated_file.is_file(),
                                 f"CLI didn't write {committed_file.name}")
                generated = generated_file.read_text(encoding="utf-8")
                # The EVK preset this example resolves routes E1M UART1, so the
                # CLI (unlike the project-less committed tree) also enables
                # uart3 (#3136).  Those blocks must be present, exactly as
                # below; everything else matches the committed tree.
                for block in (_UART3_PINCTRL_BLOCK, _UART3_DTS_BLOCK):
                    if block in generated:
                        seen.add(block)
                        generated = generated.replace(block, "", 1)
                self.assertEqual(
                    generated, committed_file.read_text(encoding="utf-8"))
            self.assertEqual(seen, {_UART3_PINCTRL_BLOCK, _UART3_DTS_BLOCK})

    def test_cli_requires_core(self) -> None:
        board_yaml = REPO / "examples" / "aen" / "aen-analog-validate" / "board.yaml"
        result = subprocess.run(
            [sys.executable, str(REPO / "scripts" / "alp_project.py"),
             "--input", str(board_yaml), "--emit", "zephyr-board",
             "--output", "/tmp/should-not-be-written"],
            cwd=REPO, capture_output=True, text=True, encoding="utf-8",
            env={**os.environ, "PYTHONIOENCODING": "utf-8"},
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("--core", result.stderr)

    def test_cli_requires_output(self) -> None:
        board_yaml = REPO / "examples" / "aen" / "aen-analog-validate" / "board.yaml"
        result = subprocess.run(
            [sys.executable, str(REPO / "scripts" / "alp_project.py"),
             "--input", str(board_yaml), "--core", "m55_he",
             "--emit", "zephyr-board"],
            cwd=REPO, capture_output=True, text=True, encoding="utf-8",
            env={**os.environ, "PYTHONIOENCODING": "utf-8"},
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("--output", result.stderr)


class TestAenLogModeDefault(unittest.TestCase):
    """Every AEN board defaults LOG_MODE to LOG_MODE_MINIMAL (issue #1373).

    Zephyr's inherited `default LOG_MODE_DEFERRED` hands every record --
    and, via CONFIG_LOG_PRINTK, the Alp SDK banner with it -- to the log
    processing thread, which runs BELOW main and is therefore starved
    outright by the non-yielding busy-loop main() the AEN bench procedure
    requires (an idling M55 makes the Secure Enclave gate the DAP and the
    SE-UART).  Measured on E1M-AEN801 silicon: zero UART bytes out of a
    running, fault-free board.

    This is a FAMILY invariant, and only two of the four AEN board trees
    are generated -- e1m_aen401_m55_hp / e1m_aen601_m55_hp are
    hand-authored, so the byte-equivalence class above cannot see them
    drift.  Hence a check over every AEN board directory on disk rather
    than over the generator's output alone.
    """

    def _aen_board_dirs(self) -> list[Path]:
        dirs = sorted(p for p in BOARDS_ROOT.glob("e1m_aen*") if p.is_dir())
        self.assertTrue(dirs, f"no AEN board trees under {BOARDS_ROOT}")
        return dirs

    def test_every_aen_board_defaults_log_mode_minimal(self) -> None:
        for board_dir in self._aen_board_dirs():
            kdc = board_dir / "Kconfig.defconfig"
            self.assertTrue(
                kdc.is_file(),
                f"{board_dir.name} has no Kconfig.defconfig to carry the "
                f"LOG_MODE default")
            text = kdc.read_text(encoding="utf-8")
            self.assertIn(
                "choice LOG_MODE\n\tdefault LOG_MODE_MINIMAL\nendchoice\n", text,
                f"{kdc} lost its LOG_MODE_MINIMAL board default -- a "
                f"busy-loop main() on this board will print nothing (#1373)")

    def test_no_aen_defconfig_assigns_the_choice_symbol_directly(self) -> None:
        """`CONFIG_LOG_MODE_MINIMAL=y` in a board `_defconfig` reaches the
        same end state when CONFIG_LOG=y, but it also assigns an INVISIBLE
        choice symbol on every CONFIG_LOG=n build -- and 47 fragments under
        examples/aen/ set CONFIG_LOG=n.  Zephyr's
        scripts/kconfig/kconfig.py::check_assigned_choice_values() then
        warns "The choice symbol LOG_MODE_MINIMAL ... was selected (set
        =y), but no symbol ended up as the choice selection" on each one.
        The Kconfig.defconfig `default` is inert there, so keep the
        `_defconfig` free of it.
        """
        for board_dir in self._aen_board_dirs():
            for defconfig in board_dir.glob("*_defconfig"):
                text = defconfig.read_text(encoding="utf-8")
                self.assertNotIn(
                    "CONFIG_LOG_MODE_MINIMAL=y", text,
                    f"{defconfig} assigns the LOG_MODE choice symbol "
                    f"directly; use the Kconfig.defconfig `choice LOG_MODE / "
                    f"default LOG_MODE_MINIMAL` form instead (#1373)")


class TestEveryAenBoardSharesTheSomLevelDefaults(unittest.TestCase):
    """Facts of the shared E1M-AEN SoM PCB must hold on every AEN board tree,
    not only the generated E8 ones (the hand-written AEN401 / AEN601 trees
    drifted from them: MRAM MPU table, flex-IO 1.8 V, TMP112 guard, I2C0,
    power-domain GPIO ports)."""

    def _aen_board_dirs(self) -> list[Path]:
        dirs = sorted(p for p in BOARDS_ROOT.glob("e1m_aen*") if p.is_dir())
        self.assertTrue(dirs)
        return dirs

    def test_every_aen_board_sets_the_mram_mpu_table_and_flex_io_default(self) -> None:
        for board_dir in self._aen_board_dirs():
            text = (board_dir / "Kconfig").read_text(encoding="utf-8")
            for sym in ("CPU_HAS_CUSTOM_FIXED_SOC_MPU_REGIONS", "ALIF_FLEX_IO_1V8"):
                self.assertRegex(
                    text, rf"config {sym}\n\tdefault y\n",
                    f"{board_dir.name}/Kconfig does not default {sym} on")

    def test_every_board_with_a_tmp112_node_guards_the_duplicate_driver(self) -> None:
        for board_dir in self._aen_board_dirs():
            nodes = "".join(p.read_text(encoding="utf-8")
                            for p in list(board_dir.glob("*.dts")) + list(board_dir.glob("*.dtsi")))
            if "ti,tmp112" not in nodes:
                continue
            text = (board_dir / "Kconfig.defconfig").read_text(encoding="utf-8")
            self.assertIn("config TMP112\n\tdefault n\n", text,
                          f"{board_dir.name} lacks the CONFIG_TMP112 duplicate-link guard (#2043)")

    def test_every_board_with_som_power_enables_its_gpio_ports_and_i2c0(self) -> None:
        for board_dir in self._aen_board_dirs():
            for p in list(board_dir.glob("*.dts")) + list(board_dir.glob("*.dtsi")):
                text = p.read_text(encoding="utf-8")
                if "alp,som-power-domain" not in text:
                    continue
                for port in ("gpio5", "gpio11"):
                    if f"<&{port} " in text:
                        self.assertRegex(
                            text, rf"&{port} \{{\n\tstatus = \"okay\";",
                            f"{p.name} uses {port} for a power domain but never enables it")
                self.assertIn("alp-i2c0 = &i2c2;", text, f"{p.name} lacks alp-i2c0")

    def test_mpu_table_cmake_gate_keeps_the_ensemble_family_guard(self) -> None:
        """Upstream selects CPU_HAS_CUSTOM_FIXED_SOC_MPU_REGIONS on many non-Alif
        SoCs; the symbol alone must never compile mpu_regions_e8.c (it reads MRAM
        DT labels and defines a second mpu_config)."""
        text = (REPO / "zephyr" / "CMakeLists.txt").read_text(encoding="utf-8")
        m = re.search(
            r"if\((?P<cond>[^)]*)\)\s*zephyr_sources_ifdef\(CONFIG_CPU_HAS_CUSTOM_FIXED_SOC_MPU_REGIONS"
            r"\s*\$\{ZEPHYR_CURRENT_MODULE_DIR\}/zephyr/soc-bridge/alif/mpu_regions_e8\.c\)",
            text)
        self.assertIsNotNone(m, "mpu_regions_e8.c is not wrapped in an if() family guard")
        self.assertIn("CONFIG_SOC_FAMILY_ENSEMBLE", m.group("cond"))


if __name__ == "__main__":
    unittest.main()
