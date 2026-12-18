// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Alp Lab AB
//
// Warnings printed by `dxrt-cli -u` / `-w` / `-C` on Alp Lab E1M-V2M modules.
// Nothing is refused or changed: the command then runs exactly as upstream.
// The dx-rt bbappend adds this file to the dx-rt library and inserts one call
// in the constructor of each of those three CLI commands.

#include <iostream>

namespace dxrt {

// kind 0: firmware update / upload, kind 1: firmware configuration
void AlpWarnFwWrite(int kind)
{
    if (kind == 0) {
        std::cerr
            << "WARNING: this module has no PMIC on the DX-M1 I2C bus. Stock DEEPX DX-M1\n"
               "firmware older than 2.7.3 leaves the NPU unusable on it, and recovery is\n"
               "not possible in the field. This runtime needs firmware 2.7.6 or later;\n"
               "use the DEEPX M.2 (mdot2) image of that version or newer."
            << std::endl;
    } else {
        std::cerr
            << "WARNING: the DX-M1 firmware configuration (including thermal throttling) is\n"
               "being changed; a wrong configuration can make the NPU unusable."
            << std::endl;
    }
}

}  // namespace dxrt
