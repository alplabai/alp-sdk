### Added — a board program for three earlier fixes on E1M-AEN (#3254)

**`tests/zephyr/aen_fix_probes` checks the fixes of #1618, #1619 and #1637 on a real module.** It covers the GPIO interrupt on a pin that the CC3501E proxy passes on to the Alif, the I2S write that is larger than a block, and the watchdog pause options. It runs from RAM on the M55-HE of an E1M-AEN803 and drives no pad. CI builds it. It has not run on a board yet; the steps are in `docs/bench/aen-fix-probes.md`.
