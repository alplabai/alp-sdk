# Recorded J-Link Commander output

Recorded with J-Link V10.16 on an E1M-AEN803. Cleaned: the lines of the probe
wrapper are left out, serial number and uptime are zeros, and `@BIN@` and `@DIR@`
stand for the image and the work folder. Everything else is as J-Link printed it.

- `ram-run-load-v1016.txt`: the load session of `scripts/bench/aen/ram-run.sh`.
- `other-core-silent-v1016.txt`: a READ of `scripts/bench/aen/other_core.py` at the port of
  the M55-HP after a flash whose boot list has no program for that core. The lines about
  the probe and the compile dates are left out. Four looks gave the same, also about 42 s
  after the write.
- `mem8-v1016.txt`: a read of a RAM console, only the first four lines of the dump.
