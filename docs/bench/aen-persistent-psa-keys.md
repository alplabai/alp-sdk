# E1M-AEN persistent PSA keys -- bench steps

The program in `tests/zephyr/aen_persistent_psa_keys` checks the recipe of
[persistent-psa-keys.md](../persistent-psa-keys.md) on a real module (alp-sdk#3218): is a PSA key
still there after a reset?

**State: all three steps passed on an E1M-AEN803 on 2027-01-02** (see "Result" below). On a PC with a
simulated flash they passed too.

| Start | What the program does | Last line |
|---|---|---|
| 1 | makes a persistent HMAC key, makes a MAC with it, saves the MAC | `RESULT step 1 of 3 PASS` |
| 2 | finds the key; the saved MAC verifies with it, a wrong MAC does not | `RESULT step 2 of 3 PASS` |
| 3 | the same check, then deletes the key, sees that it is gone, and erases the partition | `RESULT step 3 of 3 PASS, partition erased` |

The program never makes a key in step 2. So a MAC that verifies proves that it is the key of
step 1. No key is printed.

Target: E1M-AEN803, M55-HE. Code in ITCM, data in DTCM. No UART, no
watchdog, no pads except the 1.8 V mode of the flex bank, which the board files set at every start.

## What it writes

**The program writes to MRAM: `0x80300000` to `0x80317fff`, 96 KiB, and nothing else.** It does not
use the `storage_partition` of the board at `0x80560000`, because a Linux image can be there.

- The build stops if the range is another one.
- The memory protection of the core makes the rest of the MRAM read-only for this program.
- Before the first write it checks that the range is erased, or exactly as the step before left it.
  Otherwise it prints `RESULT REFUSED` and writes nothing.
- **One exception: the start before did not end.** The program knows this from its own record in the
  last 1 KiB. It then erases all 96 KiB and does not check the other 95 KiB. An image written into the
  range in between is erased.
- At the end, and after a failed step, it erases the range. Erased MRAM reads as `0x00`.

**Before the first run, make sure that the range is free on this module** (steps 2 and 3 below). The
program image of the M55-HP can use these addresses, and so can a large Linux kernel.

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

**From the first copy of the MRAM to the last one, write no other image to the module,** also not
between the three steps. After an interrupted run, start this program again before you write anything
else: the next start can erase the whole range.

1. Hold the reservation for the bench place.
2. Make a new empty directory for this run and work in it, so that no old copy can be taken for a new
   one. Save the whole MRAM, `0x80000000` to `0x8057ffff`, as `before.bin`:

   ```sh
   cd "$(mktemp -d "$HOME/psa-keys-run-XXXXXX")"
   save_mram() {  # save_mram <name>: reads only
     rm -f "$1.bin"
     printf 'si SWD\nspeed 4000\ndevice Cortex-M55\nconnect\nsavebin %s.bin 0x80000000 0x580000\nexit\n' "$1" > "$1.jlink"
     JLinkExe -nogui 1 -CommanderScript "$1.jlink" > "$1.log"
     grep 'Reading 5767168 bytes from addr 0x80000000 into file.*O\.K\.' "$1.log" &&
       [ "$(wc -c < "$1.bin")" = 5767168 ] && echo "$1.bin is good" || echo "NO COPY: see $1.log"
   }
   save_mram before
   ```

   Go on only after `before.bin is good`. `JLinkExe` can end without an error although it had no
   connection. With more than one J-Link on the computer, add `-SelectEmuBySN <serial>`. Do every
   later copy in the same way, with a new name.
3. **Check that all bytes of the range are `0x00`.** This must print `98304` and then `0`:

   ```sh
   tail -c +$((0x300000 + 1)) before.bin | head -c $((0x18000)) > range.bin
   wc -c < range.bin
   tr -d '\000' < range.bin | wc -c
   ```

   With any other result, stop: the range is in use. Check the image list of the module too, because
   an image can have zeros there.
4. If Linux runs, halt it first. Linux runs from the MRAM, and a write beside it is not tested.
5. Load and start the image from RAM, and read the output:
   `tan flash --sdk-root <alp-sdk> --project "$T" --ram --core m55_he --confirm --probe-usb-path <bus-port> --ram-console --wait 5`.
6. The last line must be the one of the table at the top: `RESULT step 1 of 3 PASS` after the first
   start. **With any other last line, or none, stop.** Save the whole MRAM under a new name
   (`save_mram stop1`) before the next start, because that start can erase the range. Then read the table below.
7. **Switch the power off and on.** This is the reset of the test. The program was only in RAM, so
   it is gone, and only the MRAM still has the key.
8. Do steps 4 to 7 again with the same image for `step 2 of 3`, and again for `step 3 of 3`.
9. Save the whole MRAM again: `save_mram after`. `cmp before.bin after.bin` must print nothing.
10. **If the copies differ, stop.** Keep both files and list the differences with
    `cmp -l before.bin after.bin | head`. Do not start the program again and do not write the first copy back
    on your own. Something else can have written in the meantime, for example Linux, and writing the
    boot table back can stop the module from starting. The person responsible for the module decides.

Loading the image again without a power cycle also starts the next step. That shows less, because
the chip was not reset.

| Last line | Meaning |
|---|---|
| `RESULT REFUSED: the partition holds data of something else; ...` | this start wrote nothing. Either the range is in use, or an earlier start was cut off while it wrote its record or erased the last 1 KiB. Do the recovery below. |
| `RESULT REFUSED: the store has changed since the last step; ...` | this start wrote nothing. Something else wrote to the range after the last step. Do the recovery below. |
| `RESULT REFUSED:` with another reason | this start wrote nothing. The image or the MRAM driver is not right. Stop. |
| `RESULT INTERRUPTED, partition erased` | the start before this one did not end. The range is erased; begin again with step 1. |
| `RESULT INTERRUPTED, partition NOT erased` | the same, but the erase failed. Do the recovery below. |
| `RESULT step N of 3 FAIL, partition erased` | a `FAIL` line above it names the check. |
| `RESULT step N of 3 FAIL, partition NOT erased` | the range still holds data, perhaps also the test key. Do the recovery below. |
| `RESULT FAIL: the record cannot be written` | the first write of this start failed. The range can hold a part of the record. Do the recovery below. |
| no `RESULT` line | the program stopped. The next start normally prints `INTERRUPTED` and erases the range; after a cut inside a record write it prints `REFUSED`. |

### Recovery

1. Do not start the program again. Save the whole MRAM in the directory of this run: `save_mram now`.
2. Compare it with the first copy: `cmp -l before.bin now.bin`. The first column is the place in the
   file, in decimal and counted from 1. The test range is 3145729 to 3244032.
3. Are all differences inside that range, and did step 3 of "Run" find only zeros there? Then the data
   is from this program, unless somebody wrote another image in between.
4. Only then, and only if the person responsible for the module agrees, write 96 KiB of `0x00` to
   `0x80300000`, with the cores stopped. A J-Link does this with `loadbin` and the device
   `AE822FA0E5597LS0_M55_HE`; its `erase` command does not clear this MRAM. It writes in blocks of
   16 KiB, and the range is exactly six of them. **Do not use `scripts/bench/aen/erase-storage.sh`:**
   it erases `0x80560000`, where Linux can be.
5. Switch the power off and on, save the MRAM again (`save_mram restored`) and compare it with
   `before.bin`. Begin again with
   step 1 only if they are equal.

This recovery was not tried on a board.

Record in alp-sdk#3218: the SDK commit, the module, whether Linux was on, and the whole output of the
three starts.

## Result

E1M-AEN803 on an E1M-EVK, 2027-01-02. The program ran from RAM (`tan flash --ram`), with a cold power
cycle of 10 s after each step. Linux was halted during the steps.

| Step | Last line | Bytes of the MRAM that differ from the copy before the step | After the power cycle |
|---|---|---|---|
| 1 | `RESULT step 1 of 3 PASS` | 213 | test range unchanged |
| 2 | `RESULT step 2 of 3 PASS` | 5 | test range unchanged |
| 3 | `RESULT step 3 of 3 PASS, partition erased` | 213 | whole MRAM as before step 1 |

- Steps 2 and 3 found the key, verified the MAC of step 1 with it, and refused a wrong MAC (`-149`).
- After the delete, the key was gone and could not be used (`-136`).
- The store used 156 bytes with the key in it, and 178 bytes after the delete.
- Outside of the test range the MRAM never changed. The copies before and after the whole test are
  equal (5767168 bytes).

Not tested on a board: the path after an interrupted run, the recovery steps above, a loss of power
during a write, and a write while Linux runs.
