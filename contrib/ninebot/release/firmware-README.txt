Ninebot TFT dashboard - firmware folder
=======================================

Put your own two 16 MiB NOR images here:

  firmware\flash0.bin    main NOR  (AP + A7 images, resources)
  firmware\flash1.bin    second NOR (LittleFS /res, fonts)

Rules:
  * exactly 16 * 1024 * 1024 bytes each
  * byte-for-byte dumps from a device you own - do not modify them
  * keep a pristine copy somewhere else; "persist=on" writes back into these
    files when the dashboard resets or QEMU exits

The launcher scans this folder on first start.  Only files whose name starts
with flash0 / flash1 are filled in automatically, because putting the wrong
image into flash0 crashes the guest immediately with an AP fault.  If your
dumps have different names, either rename them or pick them with the
"browse" buttons in the launcher.

This folder is intentionally empty in the source repository: no firmware is
distributed with it.
