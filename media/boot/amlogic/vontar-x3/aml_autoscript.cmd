# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 LiberNT contributors
#
# Vontar X3 vendor U-Boot (2015.01, no EFI): chain-load the EFI-capable second
# stage. The vendor "update" path runs this from the USB stick after
# "usb start 0" (toothpick/reset button at power-on, or "reboot update" in
# Android). Vendor USB is already up, which the second stage relies on.
#
# The second stage is linked at 0x01000000 and entered with "go" (it is a raw
# image, not a uImage). Try the usual partitions: the ESP is partition 1.
echo "LiberNT: Vontar X3 chain-load"
for libernt_part in 1 2 3; do
  if fatload usb 0:${libernt_part} 0x1000000 u-boot.ext; then
    go 0x1000000
  fi
done
echo "LiberNT: u-boot.ext not found on the USB stick"
