# Trying a new kernel without writing to the disk

As a diagram: [9. Changing the kernel](00-how-it-works.md#9-changing-the-kernel).

The running kernel loads the new one into memory and hands control over to it (kexec). If anything fails, a restart returns to the kernel on the disk. This is how the kernel with the bus fix was tested before it went into slot B.

## Why a module is needed

On this chip cores 1–3 start with the *spin-table* method and the kernel cannot stop them, so plain `kexec` refuses: `Can't kexec: CPUs are stuck in the kernel`. `trial.ko` adds the missing part:

- a core being taken down goes to EL2 with the MMU off and waits in a loop for register `0x9801aa44`, exactly as it does after the boot loader,
- during the switch it starts the hardware watchdog for 100 s,
- it checks that the memory page for the loop is reserved and empty, and that the `cpu_ops` table is where it should be. Otherwise it does not load.

The trial initramfs does not change `bootConfig` and sets the watchdog to 150 s. If you do not log in and stop it in that time, the NAS restarts into the kernel on the disk. There is a short gap between the start of the watchdog driver and the initramfs (about a second). A hang at exactly that moment means unplugging the power.

## Steps

On the computer: `bash trial-boot/prepare.sh <tree of the kernel now running on the NAS>`. The new kernel's modules must already be on the NAS, in `/lib/modules/<version>`. Then on the NAS, with the files in `/dev/shm/trial-boot`:

```
cd /dev/shm/trial-boot; cat ADDRESSES
grep get_cpu_ops /proc/kallsyms          # the address MUST be the same as in ADDRESSES
cat /sys/firmware/fdt > fdt.dtb          # the hardware description exactly as the boot loader passed it

insmod trial.ko ops=<cpu_ops address> park=0x1f06000 release=0x9801aa44 wdt=0x98007680 wdts=100
./load Image initrd fdt.dtb 0x1f05000 0x200000 0x2200000 0x1f00000
cat /sys/kernel/kexec_loaded             # 1 = ready, nothing has changed yet
systemctl kexec
```

After about 30 s log in again and **stop the watchdog**: `/dev/shm/trial-boot/wdt 0` (copy the files again, they were in RAM). An ordinary `reboot` returns to the kernel on the disk.

If `insmod` says `park page not empty`, list the free pages: `insmod trial.ko scan=0x1b00000 scanend=0x1fbe000; dmesg | grep trial`. That load always ends with an error, because it only lists.
