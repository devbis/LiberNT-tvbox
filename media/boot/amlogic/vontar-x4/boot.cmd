# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 LiberNT contributors
echo "LiberNT: searching USB storage for the Vontar X4 EFI loader"
if test -z "${kernel_addr_r}"; then setenv kernel_addr_r 0x08000000; fi
if test -z "${fdt_addr_r}"; then setenv fdt_addr_r 0x0a000000; fi
usb start
for libernt_dev in 0 1 2 3 4 5 6 7; do
	if test -e usb ${libernt_dev}:1 EFI/BOOT/BOOTAA64.EFI; then
		echo "LiberNT: loading EFI loader from usb ${libernt_dev}:1"
		if load usb ${libernt_dev}:1 ${kernel_addr_r} EFI/BOOT/BOOTAA64.EFI && load usb ${libernt_dev}:1 ${fdt_addr_r} dtb/amlogic/meson-sc2-vontar-x4.dtb && fdt addr ${fdt_addr_r} && fdt resize 0x10000; then
			bootefi ${kernel_addr_r} ${fdt_addr_r}
		else
			echo "LiberNT: failed to load EFI loader or Vontar X4 device tree"
		fi
	fi
done
echo "LiberNT: no bootable LiberNT EFI loader found on USB"
