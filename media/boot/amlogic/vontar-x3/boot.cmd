# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 LiberNT contributors
#
# Second-stage (Armbian G12A u-boot.ext) script for the Vontar X3. The distro
# boot code runs it from the partition it found it on and sets devtype, devnum
# and distro_bootpart; the LiberNT ESP is that partition, so use it as is.
echo "LiberNT: Vontar X3 EFI handoff from ${devtype} ${devnum}:${distro_bootpart}"
if test -z "${kernel_addr_r}"; then setenv kernel_addr_r 0x08080000; fi
if test -z "${fdt_addr_r}"; then setenv fdt_addr_r 0x08008000; fi
if test -n "${devtype}" -a -n "${devnum}" -a -n "${distro_bootpart}"; then
	setenv libernt_part ${devtype} ${devnum}:${distro_bootpart}
	if load ${libernt_part} ${kernel_addr_r} EFI/BOOT/BOOTAA64.EFI; then
		setenv libernt_efi_size ${filesize}
		if load ${libernt_part} ${fdt_addr_r} dtb/amlogic/meson-sm1-hk1box-vontar-x3.dtb && fdt addr ${fdt_addr_r} && fdt resize 0x10000; then
			bootefi ${kernel_addr_r}:${libernt_efi_size} ${fdt_addr_r}
		else
			echo "LiberNT: failed to load the Vontar X3 device tree"
		fi
	else
		echo "LiberNT: no EFI/BOOT/BOOTAA64.EFI on ${libernt_part}"
	fi
else
	echo "LiberNT: not started by distro boot; run this from a boot target"
fi
