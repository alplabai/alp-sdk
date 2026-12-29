# E1M-AEN persistent PSA keys -- bench steps

The program in `tests/zephyr/aen_persistent_psa_keys` checks the recipe of
[persistent-psa-keys.md](../persistent-psa-keys.md) on a real module (alp-sdk#3218): is a PSA key
still there after a reset?

**State: not run on a board yet.** On a PC with a simulated flash all three steps passed.

| Start | What the program does | Last line |
|---|---|---|
| 1 | makes a persistent HMAC key, makes a MAC with it, saves the MAC | `RESULT step 1 of 3 PASS` |
| 2 | finds the key; the saved MAC verifies with it, a wrong MAC does not | `RESULT step 2 of 3 PASS` |
| 3 | the same check, then deletes the key, sees that it is gone, and erases the partition | `RESULT step 3 of 3 PASS, partition erased` |

The program never makes a key in step 2. So a MAC that verifies proves that it is the key of
step 1. No key is printed.

Target: E1M-AEN803, M55-HE. Code in ITCM, data in DTCM. No UART, no watchdog, no pads.

## What it writes

**The program writes to MRAM: `0x80300000` to `0x80317fff`, 96 KiB, and nothing else.** It does not
use the `storage_partition` of the board at `0x80560000`, because a Linux image can be there.

- The build stops if the range is another one.
- The memory protection of the core makes the rest of the MRAM read-only for this program.
- Before the first write it checks that the range is erased, or exactly as the step before left it.
  Otherwise it prints `RESULT REFUSED` and writes nothing.
- At the end, and after a failed step, it erases the range. Erased MRAM reads as `0x00`.

**Before the first run, make sure that the range is free on this module,** with a fresh copy of the
whole MRAM. The program image of the M55-HP can use these addresses, and so can a large Linux
kernel. All bytes of the range must be `0x00`.

The recipe gives the settings subsystem all 96 blocks of the partition. The program gives it 95 and
uses the last one for its own record.

## Build

```sh
T=<alp-sdk>/tests/zephyr/aen_persistent_psa_keys
tan build --sdk-root <alp-sdk> --project "$T" \
  --board alp_e1m_aen803_m55_he/ae822fa0e5597ls0/rtss_he
```

Check the built devicetree. `storage_partition` must be at `0x300000`, and there must be no
partition at `0x560000`:

```sh
grep -A3 -E 'storage_partition:|partition@560000' "$T/build/m55_he-zephyr/build/zephyr/zephyr.dts"
```

## Run

1. Hold the reservation for the bench place. Save the whole MRAM.
2. If Linux runs, halt it first. Linux runs from the MRAM, and a write beside it is not tested.
3. Load and start the image from RAM, and read the output:
   `tan flash --sdk-root <alp-sdk> --project "$T" --ram --core m55_he --confirm --probe-usb-path <bus-port> --ram-console --wait 5`.
4. The last line must be `RESULT step 1 of 3 PASS`.
5. **Switch the power off and on.** This is the reset of the test. The program was only in RAM, so
   it is gone, and only the MRAM still has the key.
6. Do steps 2 to 5 again with the same image for step 2, and again for step 3.
7. Save the whole MRAM again. It must be equal to the first copy.

Loading the image again without a power cycle also starts the next step. That shows less, because
the chip was not reset.

| Last line | Meaning |
|---|---|
| `RESULT REFUSED: ...` | nothing was written. Find out what is in the range. |
| `RESULT INTERRUPTED, partition erased` | the start before this one did not end. The range is erased; begin again with step 1. |
| `RESULT step N of 3 FAIL, partition erased` | a `FAIL` line above it names the check. |
| no `RESULT` line | the program stopped. The next start prints `INTERRUPTED` and erases the range. |

Record in alp-sdk#3218: the SDK commit, the module, whether Linux was on, and the whole output of the
three starts.
