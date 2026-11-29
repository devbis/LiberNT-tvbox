The Vontar X3 profile uses meson-sm1-hk1box-vontar-x3.dtb on the EFI boot
partition. This unmodified DTB was copied from the DTB selected by the working
Armbian installation on a Vontar X3 / HK1 Box. Its SHA-256 is
0bcf0742581966b1d5743f65932b661e809862a9446870ed91798a4d0ba4c52e.

The DTB is provided for U-Boot EFI boot-manager FDT lookup. The firmware must
still pass the device tree to the EFI application as the platform handoff.
