echo H96: loading transition U-Boot
fatload mmc 1:3 0x01000000 LiberNT-H96-Max-V11-U-Boot-Chain.uImage
echo H96: loading RK3318 DTB
fatload mmc 1:3 0x01e00000 dtb/rockchip/rk3318-box.dtb
echo H96: starting transition U-Boot
bootm 0x01000000 - 0x01e00000
