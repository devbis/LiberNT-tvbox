# Choosing the system to boot on a TV box

Our U-Boot reads two optional text files from the FAT partition of the boot stick and, when the
stick is missing or has no mode, from the partition named `ESP` on the eMMC.
No UART is needed. The names and the format are the same for every board; a board's U-Boot patches implement them.

| board | status |
|---|---|
| S905X3 (Vontar X3) | implemented; the eMMC and `armbian` need patch 0019, builds before patch 0018 read `x3boot.cfg` and `x3boot.next` instead |
| RK3318 (H96 Max V11), S905X4 (Vontar X4) | not implemented yet |

| file | content | meaning |
|---|---|---|
| `tvboot.cfg` | `bootmode=android`, `bootmode=libernt` or `bootmode=armbian` | the default system. No file: Android |
| `tvboot.next` | `bootnext=` with the same values | for the next boot only; U-Boot blanks the file first and ignores it if it cannot |

Only the variable named in each file is read; other lines are ignored.

Rules on the Vontar X3, in this order: the stick chain (`aml_autoscript`) and `reboot update` always mean "boot from the stick",
with LiberNT from the eMMC as the fallback;
otherwise `tvboot.next` (once), otherwise `tvboot.cfg`, otherwise Android. The AV button at power-on picks the
**other** system than the default (display: `USb` = LiberNT, `Andr` = Android); holding it 6/12/18 s
still exports the eMMC (`diSC`), boot0 (`bt-0`) or boot1 (`bt-1`) over the USB gadget port.

Write the files with any editor; they must end with a newline, e.g. `printf 'bootmode=libernt\n' > tvboot.cfg`.
From LiberNT or another OS that can write FAT: `tvboot.next` with `bootnext=android` and reboot is a one-shot
switch back.

Loaders on the eMMC ESP: `EFI/LiberNT/Boot/bootmgfw.efi` with its `BCD`, `EFI/armbian/grubaa64.efi`, and the DTB under
`dtb/amlogic/`. If the stick gives the mode `libernt`, `esp.img` on the stick is tried before the eMMC, otherwise after it.
If a loader is missing, Android starts.

Where to edit the files on the eMMC:

- LiberNT: `mountvol Z: /S` with a free drive letter, edit `Z:\tvboot.cfg` (DOS line endings are accepted), then
  `mountvol Z: /D`;
- Armbian: `/boot/efi/tvboot.cfg`;
- a PC: hold the AV button for 6 s at power-on, the eMMC appears as a USB disk (eject it before leaving the mode).

Notes:

- The U-Boot looks for the stick at every start (up to three tries of about 1.5 s when there is none), so a boot
  without a stick takes a few seconds longer.
