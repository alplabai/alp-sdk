### Fixed — AEN storage tools and Linux in the same MRAM (#3218)

**`examples/aen/aen-mram-flash-validate` no longer erases a block that is in use.** It reads the first 1 KiB of `storage_partition` (`0x80560000`) first. If one byte is not erased, it prints `RESULT REFUSED` and writes nothing, because a part of a Linux image or stored data may be there. The refusal has not run on a board yet.

**`scripts/bench/aen/erase-storage.sh` now warns that it does not look for a Linux image in the window it erases.** What it erases and its exit codes are unchanged.
