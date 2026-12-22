# Choosing the system to boot on the Vontar X3

Our U-Boot reads two optional text files from the FAT partition of the boot stick (later: from the ESP on the eMMC).
No UART is needed.

| file | content | meaning |
|---|---|---|
| `x3boot.cfg` | `bootmode=android` or `bootmode=liberut` | the default system. No file or no stick: Android |
| `x3boot.next` | `bootnext=android` or `bootnext=liberut` | for the next boot only; U-Boot blanks the file first and ignores it if it cannot |

Only the variable named in each file is read; other lines are ignored.

Rules, in this order: the stick chain (`aml_autoscript`) and `reboot update` always mean "boot from the stick";
otherwise `x3boot.next` (once), otherwise `x3boot.cfg`, otherwise Android. The AV button at power-on picks the
**other** system than the default (display: `USb` = LiberNT from the stick, `Andr` = Android); holding it 6/12/18 s
still exports the eMMC (`diSC`), boot0 (`bt-0`) or boot1 (`bt-1`) over the USB gadget port.

Write the files with any editor; they must end with a newline, e.g. `printf 'bootmode=liberut\n' > x3boot.cfg`.
From LiberNT or another OS that can write FAT: `x3boot.next` with `bootnext=android` and reboot is a one-shot
switch back.

Notes:

- The U-Boot looks for the stick at every start (up to three tries of about 1.5 s when there is none), so a boot
  without a stick takes a few seconds longer.
- Changing the file over the USB gadget: the gadget mode exports the **eMMC**, so once the ESP lives on the eMMC the
  PC sees it as a normal FAT partition and the file can be edited there (eject the disk before leaving the mode).
  A stick is simply plugged into the PC. Until the eMMC has an ESP there is nothing to edit over the gadget.
