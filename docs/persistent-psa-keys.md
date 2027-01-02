# Keep PSA keys across a reset (E1M-AEN, M55-HE)

By default a PSA key is gone after a reset. This guide shows how to keep it, with
Zephyr v4.5.0 options only. There is no SDK feature and no `board.yaml` field for
this: `security.psa.its_storage`, `ps_storage` and `attestation_root` stay refused.

> **These keys are not secret.** Whoever can read the flash can get them. Whoever
> can write the flash can replace them, delete them or put an old one back. That is
> everybody with a debug probe, every program on the other M55 core, and Linux on
> the A32 cores. Use this for keys whose loss or copy does no harm. Do not use it
> for a device identity, a TLS client key or a key that protects other people's data.

> **Check the partition first.** On its first boot this recipe writes to the MRAM
> from `0x80560000`, without asking. A Linux image for the A32 cores can use the same
> addresses, and then this write destroys Linux. See "Is the partition free?" below.

**State.** The recipe builds for the M55-HE of E1M-AEN801 and E1M-AEN803. **It passed on an
E1M-AEN803 on 2027-01-02:** the key was found after a cold power cycle and was gone after the
delete ([board steps and result](bench/aen-persistent-psa-keys.md)). It was not run on an
E1M-AEN801.

## Why the keys are not secret

Zephyr calls this subsystem `SECURE_STORAGE`. The name promises more than it gives here.

- Zephyr encrypts each stored key with AES-GCM. The key for that encryption is the SHA-256
  hash of the entry number, and the entry number is in the flash too, in plain text. Anybody
  can calculate it, on any computer.
- The other choice in Zephyr hashes the device ID instead. A device ID is not a secret. It is
  also not available here, because the SDK has no device ID driver for this chip.
- So the encryption finds accidental damage. It does not stop a person.
- Nothing detects an old copy of the partition that is written back.
- Nothing detects that a key is lost. A lost key looks like a key that never existed.
- Nothing ties the data to one module. A copy works on another module with the same program.
- **A deleted key stays in the flash** until its place is written again. That can take very
  long. To remove it, erase the whole partition, as described below.
- PSA Protected Storage (`psa_ps_*`) is no better. Zephyr sends it to the same place.

Zephyr says this too. The build prints a warning about the encryption key, and the program
prints `WARNING: Using an insecure PSA ITS encryption key provider.` at every start. Leave
both on.

## Is the partition free?

> **Linux of the SDK chain and an M55 program in its normal MRAM slot do not fit together,**
> wherever the keys are. The M55-HE slot is `0x80010000` to `0x802affff`, and this Linux has its
> device tree at `0x80010000` and its kernel from `0x80020000`. Writing the program to its slot
> destroys Linux. The M55-HP slot, `0x802b0000` to `0x8054ffff`, overlaps the root file system. The
> rest of this section is only about the stored data.

The recipe stores in `storage_partition`: `0x80560000` to `0x80577fff`, 96 KiB. Only one owner
is possible. The settings subsystem formats the partition on the first boot, also when it holds
data of something else, and also when your program makes no key.

Who else can be there:

| What | Where | Conflict |
|---|---|---|
| Linux of the current SDK chain ([aen-a32-linux.md](aen-a32-linux.md)) | up to `0x8047ffff` | no |
| Linux images from before #3275 | flash window from `0x80380000` to `0x80579fff` | **yes, if the root file system is large enough.** Found on one module |
| Your own Linux image | see your image list | check |
| Boot package | ends at `0x8057ffff` and grows downwards. 32 KiB are reserved, but one module had it from `0x8056a3c0` | check |
| `examples/aen/aen-mram-flash-validate` | erases and writes the first 1 KiB, if it is erased | yes, in a partition that is still empty |

Check all three before the first start:

1. **The images.** List them with their addresses and sizes, with the command
   `maintenance -opt gettoc` of the Alif tools (SETOOLS). It needs the tools, which you get from
   Alif, and a serial connection to the SE-UART of the module
   ([aen-provisioning.md](aen-provisioning.md)). Without them, use the image list of the build that
   was written to the module. No image and not the boot package may reach into the partition.
2. **Linux, if it is on the module.** Its boot log has a line like
   `physmap platform flash device: [mem 0x80380000-0x8047ffff]`. This range must end below the
   partition.
3. **The content.** Read the 96 KiB with a J-Link. This only reads:

   ```sh
   rm -f storage.bin
   printf 'si SWD\nspeed 4000\ndevice Cortex-M55\nconnect\nsavebin storage.bin 0x80560000 0x18000\nexit\n' > read.jlink
   JLinkExe -nogui 1 -CommanderScript read.jlink | tee read.log
   grep 'Reading 98304 bytes from addr 0x80560000 into file.*O\.K\.' read.log  # must print a line
   wc -c < storage.bin                 # must be 98304
   tr -d '\000' < storage.bin | wc -c  # 0: all bytes are 0x00
   ```

   If `grep` prints nothing, the read failed, and the other results mean nothing. `JLinkExe` can end
   without an error although it had no connection, so an old `storage.bin` would look like a good one.
   With more than one J-Link on the computer, add `-SelectEmuBySN <serial>`. Erased MRAM reads as
   `0x00`, not `0xff`. If there is anything else, find out what it is before you go on. Zeros
   alone prove nothing: an image can have zeros there.

### Use another partition

It is easier to make the Linux image smaller. If that is not possible, move the partition in the
overlay of your program:

```dts
/delete-node/ &storage_partition;

&mram_storage {
	partitions {
		/* Example only: 96 KiB at 0x80300000. Choose a range that is free on your module. */
		storage_partition: partition@300000 {
			label = "storage";
			reg = <0x300000 DT_SIZE_K(96)>;
		};
	};
};
```

- **Keep the label `storage_partition`.** The SDK makes only the partition with this label
  writable for the core. With another label the first write stops the program with a memory fault.
- **Do not do this in a build with MCUboot** (`CONFIG_BOOTLOADER_MCUBOOT=y`). There the SDK
  calculates the writable range from `reserved_partition` to the end of `storage_partition`, and
  a lower address breaks that calculation.
- Start and size must be multiples of 1 KiB, with at least two blocks of 1 KiB.
- The range must be free of all images of all cores. The program image of the M55-HP can use
  `0x802b0000` to `0x8054ffff`.
- Keys in the old place are not moved.

### Erase the partition

**`scripts/bench/aen/erase-storage.sh` always erases `0x80560000` to `0x80577fff`.** It does not read
your overlay. It looks for the boot package, but not for Linux.

- **Never use it for a moved partition.** It leaves your keys where they are, and erases what is at
  `0x80560000`.
- **Never use it when Linux or another image reaches into that range.** It destroys that image.

To erase a moved partition, run a small program once, with the same overlay and without the settings
and secure storage options of the recipe. It needs `CONFIG_FLASH=y` and `CONFIG_FLASH_MAP=y`:

```c
#include <zephyr/storage/flash_map.h>

int erase_my_partition(void)
{
	const struct flash_area *area;
	int                      rc = flash_area_open(PARTITION_ID(storage_partition), &area);

	if (rc != 0) return rc;
	rc = flash_area_erase(area, 0, area->fa_size);
	flash_area_close(area);
	return rc;
}
```

How to load it: into RAM, or the way your own program is loaded. **Never write it to the M55-HE slot
(`0x80010000`) if Linux is on the module:** that destroys Linux. For RAM, the image must be linked for
the ITCM; the overlay and `.conf` in `tests/zephyr/aen_persistent_psa_keys/boards` show how, and
`tan flash --ram` loads it.

The program erases the whole partition without a question, so do the three checks first. Read it back
afterwards with the commands above and the start address of your partition, in the `savebin` line and in the `grep` line. A program with the recipe
writes its empty tables into the partition again at the next start.

## The recipe

Add this to `prj.conf` of the M55-HE program:

```
CONFIG_FLASH=y
CONFIG_FLASH_MAP=y
CONFIG_ZMS=y
CONFIG_SETTINGS=y
CONFIG_SETTINGS_ZMS=y

CONFIG_PSA_CRYPTO=y
CONFIG_SECURE_STORAGE=y
CONFIG_SECURE_STORAGE_ITS_STORE_IMPLEMENTATION_SETTINGS=y
CONFIG_SECURE_STORAGE_ITS_TRANSFORM_IMPLEMENTATION_AEAD=y
CONFIG_SECURE_STORAGE_ITS_TRANSFORM_AEAD_KEY_PROVIDER_ENTRY_UID_HASH=y

CONFIG_MBEDTLS_ENABLE_HEAP=y
CONFIG_MBEDTLS_HEAP_SIZE=4096
CONFIG_MAIN_STACK_SIZE=4096

# The algorithm of the application: HMAC-SHA-256.
CONFIG_PSA_WANT_KEY_TYPE_HMAC=y
CONFIG_PSA_WANT_ALG_HMAC=y
CONFIG_PSA_WANT_ALG_SHA_256=y
```

The random number driver also needs `CONFIG_ALP_SDK=y`, which `tan build` sets.

Then make the key persistent, and make it only if it is not there:

```c
#include <psa/crypto.h>
#include <zephyr/psa/key_ids.h>

#define MY_KEY ZEPHYR_PSA_APPLICATION_KEY_ID_RANGE_BEGIN

psa_status_t my_key_ready(void)
{
	psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
	psa_key_id_t         id;
	psa_status_t         rc = psa_get_key_attributes(MY_KEY, &attr);

	psa_reset_key_attributes(&attr);
	if (rc != PSA_ERROR_INVALID_HANDLE) {
		return rc; /* the key is there, or an entry cannot be opened */
	}
	psa_set_key_lifetime(&attr, PSA_KEY_LIFETIME_PERSISTENT);
	psa_set_key_id(&attr, MY_KEY);
	psa_set_key_type(&attr, PSA_KEY_TYPE_HMAC);
	psa_set_key_bits(&attr, 256);
	psa_set_key_algorithm(&attr, PSA_ALG_HMAC(PSA_ALG_SHA_256));
	psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_MESSAGE | PSA_KEY_USAGE_VERIFY_MESSAGE);
	return psa_generate_key(&attr, &id);
}
```

- **Make a new key only after `PSA_ERROR_INVALID_HANDLE`.** Another error can mean a damaged
  entry. A new key would hide that.
- **But `PSA_ERROR_INVALID_HANDLE` does not prove that there never was a key.** It means "not
  found". The same code comes back when the storage did not start, when the partition was erased or
  formatted, and when the table entry or the name of the key is damaged. The example then tries to
  make a new key. If that works, everything that depends on the old one fails.
- **If your application must notice a lost key, it needs its own mark** that a key was made, in
  another place than this partition. For example, a server knows the key of each module. If the mark
  is there and the key is not, report it and do not make a new key.
- **Use key IDs from `ZEPHYR_PSA_APPLICATION_KEY_ID_RANGE_BEGIN` on.** Other parts of Zephyr
  have their own ranges.
- **A large key needs more room.** One entry holds `CONFIG_SECURE_STORAGE_ITS_MAX_DATA_SIZE`
  bytes, 128 by default, including 36 bytes that Mbed TLS adds. Raise it for RSA keys. It
  also needs more stack, and an entry must fit in a block of 1 KiB.
- `security.psa.persistent_slots` in `board.yaml` is the number of keys in RAM. It does not
  store anything.

### Do not change these later

After a change of one of these, a new program version does not find the old keys, or cannot
open them:

- the `KEY_PROVIDER` option. It is in the recipe because Zephyr's default can change with the
  drivers in the build
- `CONFIG_SECURE_STORAGE_64_BIT_UID` and the encryption method (`..._AEAD_SCHEME_...`)
- `CONFIG_SETTINGS_ZMS_SECTOR_SIZE_MULT`, the storage back end (ZMS), and the partition

## What fits the MRAM

- **Writes.** The MRAM is written in words of 16 bytes and has erase blocks of 1 KiB. ZMS accepts
  words of up to 32 bytes. It does not erase here, because the MRAM can be written again directly.
- **Random numbers.** New keys come from the random number generator of the Secure Enclave. If it
  does not answer, making a key fails. There is no weak replacement.
- **Size and wear.** A new 256-bit key takes about 192 bytes. ZMS goes through all 96 blocks before
  it uses one again, which is several hundred new keys. The MRAM is specified for 100000 cycles.
  Reading a key and a normal start write nothing. So wear matters only if a program makes or
  changes keys all the time.
- **Loss of power.** ZMS is made to survive a power cut during a write. This was not tested on a
  board.

## Limits

- **M55-HE only.** The board files switch `storage_partition` off for the M55-HP. Two cores must not
  use it at the same time: there is no lock between them.
- **Not on V2N and V2M.** Their Cortex-M33 has no flash that a program may write.
- **Beside a running Linux: not tested.** Linux runs its kernel directly from the MRAM. Whether a
  write by the M55-HE disturbs it was not measured.
- **Other data in the same partition.** Everything that uses Zephyr settings, for example Bluetooth
  pairing, shares the partition with the keys. That is fine. A program that opens
  `storage_partition` in another way, for example with NVS or LittleFS, destroys them.
- **Before you ship a module,** erase the partition. Test keys stay readable otherwise. Read
  "Erase the partition" above first: the SDK script is only for the partition at `0x80560000`, and only
  without Linux there.
