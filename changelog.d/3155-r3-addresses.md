### Changed — on the E1M EVK r3, the I2C addresses of absent parts are not defined, and there is no primary IMU (#3155)

**A build with `hw_rev: r3` and `preset: e1m-evk` no longer defines `EVK_I2C_ADDR_ICM42670`, `EVK_I2C_ADDR_BMI323`, `EVK_I2C_ADDR_BMP581`, `EVK_I2C_ADDR_TCAL9538_MAIN` or `EVK_I2C_ADDR_TCAL9538`.** The 2641-R3 board does not have these parts. Code that uses one of these names now fails to compile on r3. Builds for r1, r2 and the default revision do not change.

- **To probe such an address on purpose,** use the same name with the `_NOT_ASSEMBLED` suffix. It holds the r2 address.
- **`defaults.primary_imu` is `null` on r3.** Board presets have a new key for this, `hw_revisions.<rN>.default_overrides`. A revision that turns the `primary_imu` part off must set it.

**Still unknown for r3:** the LCD power, LCD reset, touch reset and camera enable wiring without the TCAL9538, and the SD card mux. No R3 board has been tested.
