### Fixed: `tier-a-libraries` CI again gets past Zephyr workspace setup

**The `tier-a-libraries` CI jobs install `jsonschema` together with `west`.** Since the Zephyr v4.5.0 bump (#3164), `west zephyr-export` imports `scripts/pylib/build_helpers/domains.py`, which needs `jsonschema`. In `pr-tier-a-libraries.yml` that step ran before the requirements install, so every matrix leg (E1M-AEN801, E1M-V2M101, E1M-V2N101) failed with `ModuleNotFoundError: No module named 'jsonschema'`.
