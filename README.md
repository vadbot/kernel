Mainline Linux kernel for Allwinner, Rockchip and a few other boards
-------------------------------------------------------------------

Linux 7.x with out of tree support for the devices below. Everything is
carried as topic branches on top of the `v7.x` tag and merged into
`orange-pi-7.x`; see "How this tree is organized" at the bottom.

### Allwinner

- Orange Pi One, PC, PC 2, 3
- PinePhone 1.0, 1.1, 1.2 and 1.2b
- PineTab
- TBS A711 Tablet
- PocketBook Touch Lux 3
- Banana Pi M2 Zero, M2 Ultra, M2 Berry (HDMI audio)

### Rockchip

- PinePhone Pro (RK3399)
- Pinebook Pro (RK3399)
- RockPro64 (RK3399)
- PineTab2 (RK3566)
- Orange Pi 5 Plus (RK3588)
- QuartzPro64 (RK3588)
- Luckfox Pico Mini B (RV1103), Pico Pro Max (RV1106), Lyra (RK3506)

### Other

- EBAZ4205 (Xilinx Zynq)
- Htek UC924 SIP phone (Ralink MT7628)


Features in addition to mainline
--------------------------------

- [All] USB Type-C: TCPM core fixes, FUSB302 and HUSB311 TCPC drivers, and a
  reworked RK3399/RK356x Type-C stack - orientation and mode switching via
  the modern `typec_mux`/`typec_switch`/`usb_role_switch` interfaces,
  DisplayPort alternate mode, BC1.2 charger detection, and USB3 PHY power
  cycling on role change
- [All] Battery charging and PMIC support: AXP20x/AXP803, RK817, RK818
- [All] Cameras: sun6i-csi capture bridge plus HM5065, GC2145, OV5640 and
  IMX258 sensor drivers
- [Orange Pi One/PC/PC2] More aggressive CPU operating points
- [Orange Pi One/PC/PC2] On-board micro-switches act as a power off button
- [Orange Pi One/PC/PC2/3, Banana Pi M2 *] HDMI audio
- [Orange Pi 3] Ethernet
- [Allwinner] Suspend to memory on A83T via SCPI, RTC wakeup after shutdown
- [Allwinner] MUSB fixes and internal DMA support for the A64 USB OTG port
- [Allwinner] sun4i-drm: cursor plane, gamma correction, taking over the
  display pipeline from p-boot
- [TBS A711] HM5065 (rear camera), GC2145 (front camera), NFC, 3G modem,
  vibrator, charging LED
- [PinePhone] WiFi, Bluetooth, audio, modem power management, USB-C with
  HDMI out through the ANX7688 bridge, cameras, PMIC improvements, power
  management
- [PinePhone] Keyboard case: input driver, IP5xxx charger, power manager
- [PinePhone Pro] Type-C port, internal display, sound, modem, sensors,
  charger, camera flash
- [PineTab2] Type-C port, BES2600 WiFi
- [PocketBook Touch Lux 3] E-ink display and touchscreen
- [Htek UC924] Ethernet, DSA switch, I2S/PCM audio, GDMA

Pre-built u-boot and kernels are available at https://xff.cz/kernels/


Firmware
--------

You may need firmware files for some of the functionality. Those are
available at: https://megous.com/git/linux-firmware

If you want to reproduce the pre-built kernels exactly, uncomment
`CONFIG_EXTRA_FIRMWARE_DIR` and `CONFIG_EXTRA_FIRMWARE` in the defconfigs and
point `CONFIG_EXTRA_FIRMWARE_DIR` at a clone of the repository above.

You can also leave those two options commented out and copy the contents of
https://megous.com/git/linux-firmware to `/lib/firmware/` on the target
device.


Build instructions
------------------

These are rudimentary instructions and you need to understand what you're
doing. They are just the core steps required to build ATF, u-boot and the
kernel. Downloading, verifying and renaming to the correct directories is not
described. You should be able to infer the missing steps for your needs.

Get the toolchains from:

- https://releases.linaro.org/components/toolchain/binaries/latest/aarch64-linux-gnu/
  for 64-bit boards (Orange Pi PC2/3, PinePhone, and everything Rockchip)
- https://releases.linaro.org/components/toolchain/binaries/latest/arm-linux-gnueabihf/
  for 32-bit boards (Orange Pi One/PC, PocketBook, TBS A711, EBAZ4205)

Extract the toolchains and prepare the environment:

    CWD=`pwd`
    OUT=$CWD/builds
    SRC=$CWD/u-boot
    export PATH="$PATH:$CWD/Toolchains/arm/bin:$CWD/Toolchains/aarch64/bin"

For Orange Pi PC2, Orange Pi 3 or PinePhone:

    export CROSS_COMPILE=aarch64-linux-gnu-
    export KBUILD_OUTPUT=$OUT/.tmp/uboot-pc2
    rm -rf "$KBUILD_OUTPUT"
    mkdir -p $KBUILD_OUTPUT $OUT/pc2

Get and build ATF from https://github.com/ARM-software/arm-trusted-firmware:

    make -C "$CWD/arm-trusted-firmware" PLAT=sun50i_a64 DEBUG=1 bl31
    cp "$CWD/arm-trusted-firmware/build/sun50i_a64/debug/bl31.bin" "$KBUILD_OUTPUT"

Use `sun50i_a64` for Orange Pi PC2 or PinePhone and `sun50i_h6` for
Orange Pi 3.

Build u-boot from https://megous.com/git/u-boot/ (`opi-v2020.04` branch) with
the appropriate defconfig (`orangepi_one_defconfig`, `orangepi_pc2_defconfig`,
`orangepi_pc_defconfig`, `orangepi_3_defconfig`, `tbs_a711_defconfig`,
`pinephone_defconfig`).

That u-boot branch already has the necessary patches integrated and is
configured for quick u-boot/kernel startup.

    make -C u-boot orangepi_pc2_defconfig
    make -C u-boot -j5

    cp $KBUILD_OUTPUT/.config $OUT/pc2/uboot.config
    cat $KBUILD_OUTPUT/{spl/sunxi-spl.bin,u-boot.itb} > $OUT/pc2/uboot.bin

Get the kernel from this repository and check out the latest
`orange-pi-7.x` branch.

Build the kernel for 64-bit boards:

    export ARCH=arm64
    export CROSS_COMPILE=aarch64-linux-gnu-
    export KBUILD_OUTPUT=$OUT/.tmp/linux-arm64
    mkdir -p $KBUILD_OUTPUT $OUT/pc2

    make -C linux orangepi_defconfig
    # or make -C linux pinephone_defconfig
    make -C linux -j5 clean
    make -C linux -j5 Image dtbs

    cp -f $KBUILD_OUTPUT/arch/arm64/boot/Image $OUT/pc2/
    cp -f $KBUILD_OUTPUT/.config $OUT/pc2/linux.config
    cp -f $KBUILD_OUTPUT/arch/arm64/boot/dts/allwinner/sun50i-h5-orangepi-pc2.dtb $OUT/pc2/board.dtb

Build the kernel for 32-bit boards:

    export ARCH=arm
    export CROSS_COMPILE=arm-linux-gnueabihf-
    export KBUILD_OUTPUT=$OUT/.tmp/linux-arm
    mkdir -p $KBUILD_OUTPUT $OUT/pc

    make -C linux orangepi_defconfig
    # or make -C linux tbs_a711_defconfig
    # or make -C linux pocketbook_touch_lux_3_defconfig
    # or make -C linux ebaz4205_defconfig
    make -C linux -j5 clean
    make -C linux -j5 zImage dtbs

    cp -f $KBUILD_OUTPUT/arch/arm/boot/zImage $OUT/pc/
    cp -f $KBUILD_OUTPUT/.config $OUT/pc/linux.config
    cp -f $KBUILD_OUTPUT/arch/arm/boot/dts/allwinner/sun8i-h3-orangepi-pc.dtb $OUT/pc/board.dtb
    # Or use sun8i-h3-orangepi-one.dtb for Orange Pi One

Defconfigs carried by this tree:

- `arm64`: `orangepi_defconfig`, `pinephone_defconfig`,
  `pinephone_multidist_defconfig`
- `arm`: `orangepi_defconfig`, `tbs_a711_defconfig`,
  `pocketbook_touch_lux_3_defconfig`, `ebaz4205_defconfig`


PinePhone
---------

I don't run u-boot on PinePhone, so the pre-built kernel packages don't come
with u-boot built for PinePhone.


How this tree is organized
--------------------------

Every change lives on a topic branch based directly on the `v7.x` tag.
`orange-pi-7.x` is the integration branch: it merges each topic branch in
turn.


Have fun!
