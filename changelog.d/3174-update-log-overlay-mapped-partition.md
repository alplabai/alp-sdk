### Fixed — update-log persist test overlay on Zephyr v4.5.0

**The `alp.unit.update_log.persist` test builds again on Zephyr v4.5.0.** Zephyr v4.5.0 only recognises a partition node that carries its own `zephyr,mapped-partition` compatible, so the test overlay's `alp_ulog_partition` stopped existing and the persist-only test hook failed to link. The native_sim overlays now set the compatible. A board that carves its own `alp_ulog_partition` needs the same property, or the update log quietly falls back to the RAM store.
