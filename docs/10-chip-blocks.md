# What is in the chip, and what works

As a diagram: [11. Video hardware](00-how-it-works.md#11-video-hardware).

The RTD1295 was made for TV boxes, so it has many parts that a NAS does not use. This table compares this system with the newest public Realtek sources we found: the Linux 4.1.7 tree in [BPI-1296-Android7](https://github.com/BPI-SINOVOIP/BPI-1296-Android7) (commit `d377aa6e`, July 2020; `Openwrt/linux-4.1.7/drivers`). Its kernel code is GPL. The user-space libraries (`android/hardware/realtek`) are mostly closed.

## Works

| Block | Driver here | Realtek's file |
|---|---|---|
| CPU clocks 600–1400 MHz, temperature, throttling | `rtd129x-scpu-clk`, `rtd129x-thermal` | `cpufreq`, `thermal/realtek` |
| Voltage regulators, power off | `g2227-regulator`, `wdmc-poweroff` | `regulator` |
| Clocks and resets, pins, GPIO, PWM (LED), UART, five I2C buses, SPI flash, clock, watchdog | kernel port, `rtd1295-ve` adds the video clocks | `clk/realtek`, `pinctrl/realtek`, ... |
| SATA, Ethernet, USB | `ahci_rtd1295`, `r8169`, `rtk-dwc3` | `ata/ahci_rtk.c`, `net/ethernet/realtek`, `usb/dwc3` |
| Video codecs, scaler | [07-video](07-video.md) | `soc/realtek/rtd129x/rtk_ve`, `rtk_ve3` |
| JPEG encoder and decoder | `rtd1295-jpu` | `rtk_ve/jdi/jpu.c` |
| Mali-T820 GPU | `panfrost` from the kernel, `rtd1295-gpu` | closed library |
| Random number generator | `rtd1295-rng` | `char/hw_random/rtd1295-rng.c` |
| Fuses (calibration values, chip number), read only | `rtd1295-efuse`, loaded by hand | `rtd129x_efuse.c` |

## Extra drivers that nothing loads by itself

My Cloud Home has no socket or part for these blocks, but other boards with this chip do. The drivers are small, were written for Linux 6.18 from the registers in Realtek's GPL code, and are built together with the others. Load one with `modprobe NAME`. To load it at every start, put its name in a file in `/etc/modules-load.d/`.

| Module | What it gives | What was checked here |
|---|---|---|
| `rtd1295-cec` | HDMI-CEC as `/dev/cec0` (`cec-ctl` from `v4l-utils`). There is no HDMI driver, so set the address yourself: `cec-ctl --playback --phys-addr 1.0.0.0` | takes an address and sends a message; with no cable it reports "nobody answered", as it should. Not tried with a TV |
| `rtd1295-ir` | infrared receiver; the kernel's decoders for NEC, RC-5, RC-6, Sony and others (`ir-keytable`). It does not switch the pin of the chip to infrared: the boot loader or the device tree must do it | loads, its interrupt stays quiet. The conversion of the signal was checked on a PC with 2000 made-up remote control codes. Not tried with a real receiver |
| `rtd1295-adc` | four analogue inputs, `/sys/bus/iio/devices/*/in_voltage*_raw` | loads and gives steady numbers (49, 49, 127, 127). Not tried with a known voltage |
| `rtd1295-fan` | fan speed as `fan1_input`. `pin=1` gives pin GPIO 9 to the sensor | loads and shows 0 rpm. Not tried with a fan |
| `rtd1295-mcp` | AES-128 in the crypto block, under the names `rtd1295-ecb-aes` and `rtd1295-cbc-aes` | 240 blocks of data of different sizes gave the same result as the processor. It is slower: 34 MB/s against 117 MB/s, and does not save processor time, so use it only if you have a reason |

The checks are `tests/cec.py` and `tests/aes.py`. `rtd1295-fan` and `rtd1295-mcp` need the clocks from `rtd1295-ve`, which `modprobe` loads first.

## Does not work: the display and the sound

**Both hang on one closed program.** Sound decoding, sound output *and* the whole picture output (windows, mixer, TV timing, HDMI) are done by a separate MIPS processor. Realtek's kernel drivers only send it orders, such as `VIDEO_RPC_VOUT_ToAgent_SetHDMI`. The program is on partition 7 of the factory disk and has no source code.

This system does not start that program:

- It runs beside Linux with access to the whole memory, and it was built for the memory map of the 2016 Android kernel. If it writes where Linux now keeps the disk cache, it can damage your files. We did not try this on a NAS with data.
- The board has no HDMI or sound socket, so nobody could check the result.

The processor stays with its clock off. The memory it needs (`0x01b00000`) is still reserved in the device tree, so an experiment on a board without a disk is possible.

There is a lead for anybody who has a board with a socket. Realtek's boot loader starts DisplayPort without that program: `LK/platform/rtd1295/dptx/logo_disp_dptx.c` in the same repository writes the display clocks, the timing and the link registers itself, and `LK/tools/flash_writer/tools/logo_changer/vo_reg.h` names the registers of the picture mixer of an older chip. For HDMI the boot loader only prepares the settings, and the program does the rest. A driver from these files would need a screen to work with, so there is none here.

| Block | Why not |
|---|---|
| HDMI output, frame buffer | need the program above |
| DisplayPort | possible without the program, see above, but no board to try it on |
| Sound: ALSA, SPDIF, I2S | need the program above |
| HDCP | also needs secret keys, which only licensed manufacturers get |
| HDMI input | Realtek's driver links a closed library (`cipher.lib`) |

## Not done, because it brings nothing here

| Block | Reason |
|---|---|
| Smart card reader | nothing is connected, and Linux has no common interface for such readers |
| Memory copying engine (MD) | useful only to Realtek's display code |
| eMMC, SD card, NAND, PCI Express | nothing is connected. These drivers are large and set voltages and signal timing, so writing them without a board to try them on would be guessing |
| Network address translation in hardware | meant for the RTD1296 router boards |
| CPU sleep states | Realtek's own `cpuidle-rtk.c` only switches the standard ones off |
