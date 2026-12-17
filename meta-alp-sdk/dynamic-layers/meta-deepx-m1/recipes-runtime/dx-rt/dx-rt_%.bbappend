# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Alp Lab AB
#
# meta-deepx-m1's dx-rt recipes declare `PACKAGES:append = " ${PN}-cli
# ${PN}-examples"`, which puts both sub-packages AFTER ${PN}.  Packaging
# hands each file to the FIRST package whose FILES matches, and ${PN}'s
# default FILES already covers ${bindir}/*, so dxrt-cli / dxrtd /
# run_model / dxtop / dxbenchmark and bin/examples/* all land in dx-rt and
# dx-rt-cli is never written (empty, not ALLOW_EMPTY).  An image that
# installs dx-rt-cli (e1m-v2m-deepx.inc) then fails do_rootfs with
#     Error: Unable to find a match: dx-rt-cli
# Drop the ${bindir}/* glob from ${PN} so those files fall through to the
# sub-packages' own FILES.  (Reordering PACKAGES instead does not work
# from a bbappend: :remove would also strip the recipe's own :append
# entries, and listing a package twice is a packaging error.)
#
# In dx-rt 3.5.1, dxrt-cli, run_model and parse_model are symlinks to
# dxcli, dxrun and dxparse, which FILES:${PN}-cli does not name. With the
# glob removed those three binaries would ship in no package and the
# symlinks would dangle, so add them to ${PN}-cli here.
FILES:${PN}:remove = "${bindir}/*"
FILES:${PN}-cli += "${bindir}/dxcli ${bindir}/dxrun ${bindir}/dxparse"

# #2398: run DX-M1 clients through the dxrtd service. Without it two
# processes using the DX-M1 at once hang (no daemon arbitrates the device)
# and a client killed mid-request wedges the NPU until reboot. dx-rt 3.5.1
# already builds with -DUSE_SERVICE=ON and ships dxrt.service, but installs
# the unit only when DXRT_USE_SYSTEMD = "1" (upstream sets it for
# smarc-rzg3e alone; other machines get a SysV script). This image runs
# systemd, so e1m-v2m-deepx.inc sets DXRT_USE_SYSTEMD:pn-dx-rt = "1". It is
# set there, not here: the recipe reads it in an `inherit ${@...}` line,
# which is expanded before any bbappend is applied. Limit, even with
# dxrtd: at most 3 DISTINCT NPU core sets live on one DX-M1 at a time
# (kernel driver DX_NORMAL_QUEUE_MAX = 3; a 4th makes dx-rt abort / kill
# dxrtd). See <alp/ext/deepx/inference.h>.
#
# Upstream packages dxrt.service in ${PN}, but dxrtd (its ExecStart) is in
# ${PN}-cli once the ${bindir} glob above is removed. An image that pulled
# only dx-rt would get an enabled unit with no daemon, restarting every
# 2 s. Ship the unit with the daemon.
SYSTEMD_PACKAGES = "${PN}-cli"
SYSTEMD_SERVICE:${PN}-cli = "dxrt.service"
SYSTEMD_AUTO_ENABLE:${PN}-cli = "enable"
FILES:${PN}:remove = "${systemd_system_unitdir}/dxrt.service"
FILES:${PN}-cli += "${systemd_system_unitdir}/dxrt.service"

# Upstream's systemd branch (written for smarc-rzg3e) also makes
# /etc/profile.d/dxrt_env.sh force TERM=xterm-256color for vt100/vt220/
# dumb login shells, image-wide. Keep only the TERMINFO export that every
# other machine gets, so a serial console keeps the TERM it negotiated.
do_install:append() {
    printf '#!/bin/sh\nexport TERMINFO=/etc/terminfo\n' > ${D}${sysconfdir}/profile.d/dxrt_env.sh
    chmod 0644 ${D}${sysconfdir}/profile.d/dxrt_env.sh
}

# Alp Lab E1M-V2M modules have no PMIC on the DX-M1's I2C. DEEPX firmware
# before 2.7.3 needs one: stock builds of it leave the NPUs dead on these modules
# (dxrt_polling_ack: timeout), and recovery then needs the ROM-UART path.
# Firmware 2.7.3 and later works (2.8.1 verified on E1M-V2M103), and this
# runtime needs 2.7.6 or later. So `dxrt-cli -u` (fwupdate), `-w`
# (fwupload) and `-C` (fwconfig_json) print a warning to stderr before
# running. Nothing is refused and nothing else
# changes: the command proceeds exactly as upstream, and the library entry
# points (Configuration::SetFWConfigWithJson, the Python package) are not
# touched, so profiling works as upstream.
#
# alp_fw_warning.cpp is Alp code, added to the library (lib/ is globbed).
# The constructor of each of the three commands gets one inserted call; the
# edit is a sed on the constructor names, not a patch, so no DEEPX source is
# reproduced here. It fails the build when a constructor is not found, which
# is what happens if a dx-rt pin bump renames them (this "%" append covers
# every PV in the layer; only 3.5.1, SRCREV 9b815ef, was checked).
FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"
SRC_URI += "file://alp_fw_warning.cpp"

do_configure:prepend() {
	install -m 0644 ${WORKDIR}/alp_fw_warning.cpp ${S}/lib/alp_fw_warning.cpp
	# do_configure can re-run without a fresh unpack, when ${S}/lib/cli.cpp is
	# already edited; the guard keeps the calls from being inserted twice.
	if [ "$(grep -c "AlpWarnFwWrite(" ${S}/lib/cli.cpp)" != "3" ]; then
		awk '
			/^FWUpdateCommand::FWUpdateCommand\(/ { call = "0" }
			/^FWUploadCommand::FWUploadCommand\(/ { call = "0" }
			/^FWConfigCommandJson::FWConfigCommandJson\(/ { call = "1" }
			{ print }
			call != "" && $0 == "{" { print "    void AlpWarnFwWrite(int); AlpWarnFwWrite(" call ");"; call = "" }
		' ${S}/lib/cli.cpp > ${S}/lib/cli.cpp.alp
		n=$(grep -c "AlpWarnFwWrite(" ${S}/lib/cli.cpp.alp || true)
		if [ "$n" != "3" ]; then
			bbfatal "dx-rt: expected the three CLI command constructors in lib/cli.cpp (inserted $n of 3 calls); update this bbappend for the new dx-rt version"
		fi
		mv ${S}/lib/cli.cpp.alp ${S}/lib/cli.cpp
	fi
}
