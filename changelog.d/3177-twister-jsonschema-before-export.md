### Fixed — twister shards install jsonschema before `west zephyr-export` (#3177)

**The `pr-twister` shards set up their Zephyr v4.5.0 workspace again.** Zephyr v4.5.0's `west zephyr-export` imports `build_helpers/domains.py`, which needs `jsonschema`, but `pr-twister.yml` installed it only after that step, so every shard failed with `ModuleNotFoundError: No module named 'jsonschema'`. `jsonschema` is now installed together with west, as #3173 already did for the tier-a workflow. Dev PRs mostly skip these shards through path selection, so the break first showed on the v0.19.0-rc1 release PR.
