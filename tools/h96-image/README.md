# H96 Max V11 SD image (GitHub Actions)

`.github/workflows/h96-image.yml` builds the complete bootable SD-card image and uploads it as a
`LiberNT-H96-Max-V11-SD-<type>-<commit>.zip` artifact (unzip, then write the `.img` to the card).

Everything the image needs besides the source tree lives here:

| Path | What |
| --- | --- |
| `u-boot-patches/` | The H96 series on top of upstream U-Boot `v2026.04` (`git format-patch`), applied by `build-uboot.sh` |
| `chainload/build-chain-image.sh` | Wraps U-Boot into the Linux-protocol uImage the Rockchip miniloader starts |
| `blobs/idbloader.bin` | RK3318 miniloader (sector 64 of the Multitool image, 120 KiB) |
| `blobs/trustos.img` | RK3318 trust package from the Multitool BSP |
| `blobs/rk3318-box.dtb` | Armbian `rk3318-box` device tree |
| `blobs/nvram_4334.txt` | BCM4334 NVRAM taken from the box's Android |
| `build-uboot.sh` | Clones U-Boot `v2026.04`, applies the patches, builds `u-boot-dtb.bin` + the chain uImage |
| `assemble-sd-image.sh` | Writes the miniloader, U-Boot and trust into `LiberNT.img` at their fixed sectors |

The Mali-450 (lima) Mesa driver comes from the `mesa` feed. The workflow points the feed at
`https://github.com/devbis/libernt-mesa.git` branch `libernt-h96-mali450`; set the repository variables
`H96_MESA_FEED_URL` / `H96_MESA_FEED_BRANCH` to use another one.

Refreshing the U-Boot series after changing the local tree:

    git -C u-boot format-patch --binary -N -o tools/h96-image/u-boot-patches v2026.04..HEAD
