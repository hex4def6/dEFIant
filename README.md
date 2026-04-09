# dEFIant

A 92KB graphical UEFI diagnostic toolkit. Boots from USB on any UEFI machine. No operating system required.

![dEFIant screenshot](screenshot1.png)

Flash to a USB drive, boot any machine from it, and get a full graphical environment with hardware diagnostics, a file editor, boot manager, and a direct Linux kernel loader — all without needing a working OS.

**Use cases:**
- Machine won't boot — diagnose CPU, memory, disks, UEFI variables, Secure Boot keys
- Broken GRUB — boot Linux directly, bypassing the bootloader entirely
- Edit `grub.cfg` or `fstab` from a graphical text editor before the OS loads
- Reorder UEFI boot entries without entering BIOS setup
- Hide disks before running an installer to prevent it targeting the wrong drive
- Run memtest86+ or other EFI diagnostics

## Features

### Desktop Environment
- Windows 3.1-style GUI with draggable windows, taskbar, and clock
- Mouse support (UEFI protocols + PS/2 fallback)
- Full keyboard navigation (arrow keys, Tab, Enter, Escape)
- Double-buffered rendering (no flicker)
- 8x8 bitmap font, all text rendered to framebuffer

### Applications

| App | Description |
|-----|-------------|
| **Terminal** | Command shell with ls, cd, cat, edit, mkdir, touch, rm, boot, run, ramdisk, passwd |
| **File Manager** | Browse and open files. Click files to edit, directories to navigate |
| **Text Editor** | Edit files with Ctrl+S to save. Line numbers, cursor, status bar |
| **CPU Info** | CPUID: vendor, brand, family/model/stepping, feature flags (SSE/AVX/AES), cache sizes |
| **Memory Map** | UEFI memory map: every region with physical address, size, type |
| **Disk Info** | Block I/O devices: size, block size, removable/readonly flags. Hide/unhide disks |
| **USB Devices** | Enumerate all USB devices: VID:PID, class, manufacturer, product strings |
| **Boot Manager** | View and reorder UEFI boot entries. Writes directly to NVRAM |
| **EFI Variables** | Browse all UEFI NVRAM variables: name, size, attributes |
| **Boot Linux** | Scan all partitions for kernels, boot directly via Linux boot protocol (bypasses GRUB) |
| **Network Info** | Show NICs: MAC address, link status, state |
| **Secure Boot** | View Secure Boot status, PK/KEK/db/dbx databases, X.509 certificate Common Names |
| **Clock** | Large time display |
| **About** | System info |

### Special Features

- **Run EFI programs**: `run MEMTEST.EFI` in the terminal (memtest86+ included)
- **Direct Linux boot**: Loads kernel + initrd via Linux boot protocol, builds E820 memory map, calls ExitBootServices. No GRUB needed.
- **Autoboot**: Create `autoboot.cfg` with a kernel filename to skip the GUI and boot directly
- **RAM disk**: Create a 256MB FAT32 RAM disk that persists to Linux via EFI variable. Write files from dEFIant, read them from Linux.
- **Hide disks**: Disconnect Block I/O from selected disks before booting an installer to prevent it from targeting the wrong drive
- **Telnet server**: On firmware with TCP4 stack, listens on port 2323 with password auth

## How to use

### Flash to USB
1. Download a pre-built `defiant.img`, or build it yourself with `./build.sh --img`
2. Flash with [Balena Etcher](https://etcher.balena.io/) or `sudo dd if=defiant.img of=/dev/sdX bs=1M status=progress`
3. Boot any UEFI machine from the USB drive

### Or copy manually
1. Format a USB drive as FAT32
2. Create `EFI/BOOT/` directory
3. Copy `BOOTX64.EFI` there
4. Optionally copy `MEMTEST.EFI` to the root

### Test in QEMU
```
powershell -ExecutionPolicy Bypass -File build.ps1
```

## Building from source

### Linux / WSL

**Requirements:**
```bash
sudo apt-get install gcc-mingw-w64-x86-64 parted mtools
```

**Build EFI binary only:**
```bash
./build.sh
```

**Build EFI binary + flashable disk image:**
```bash
./build.sh --img
# produces defiant.img — flash with Balena Etcher or:
# sudo dd if=defiant.img of=/dev/sdX bs=1M status=progress
```

### Windows (MSYS2)

**Requirements:**
- MSYS2 (`C:\msys64`): `pacman -S mingw-w64-x86_64-gcc`
- QEMU (optional, for testing)

**Build + launch in QEMU:**
```powershell
powershell -ExecutionPolicy Bypass -File build.ps1
```

**Build only:**
```powershell
$env:PATH = "C:\msys64\mingw64\bin;" + $env:PATH
gcc -ffreestanding -nostdlib -mno-red-zone -mno-stack-arg-probe -fno-stack-protector -std=c11 -Wall -O2 -c main.c -o main.o
gcc -ffreestanding -nostdlib -mno-red-zone -mno-stack-arg-probe -fno-stack-protector -std=c11 -Wall -O2 -c bootproto.c -o bootproto.o
gcc -ffreestanding -nostdlib -mno-red-zone -mno-stack-arg-probe -fno-stack-protector -std=c11 -Wall -O2 -c telnet.c -o telnet.o
gcc -nostdlib "-Wl,--subsystem,10" "-Wl,--entry,efi_main" "-Wl,--image-base,0x400000" -e efi_main -o BOOTX64.EFI main.o bootproto.o telnet.o
```

### Project structure
| File | Description |
|------|-------------|
| `main.c` | GUI, window manager, all applications (~3500 lines) |
| `efi.h` | UEFI type definitions and protocol structs |
| `font8x8.h` | 8x8 bitmap font data |
| `bootproto.c` | Direct Linux boot protocol implementation |
| `bootproto.h` | Boot protocol header |
| `telnet.c` | Telnet server (for firmware with TCP4) |
| `telnet.h` | Telnet header |
| `build.ps1` | Build + QEMU launch script (Windows) |
| `build.sh` | Build script for Linux/WSL (produces `BOOTX64.EFI` and optionally `defiant.img`) |

## Terminal commands

```
help              - show commands
ls                - list files
cd <dir>          - change directory
cat <file>        - display file
edit <file>       - open in text editor
mkdir <dir>       - create directory
touch <file>      - create empty file
rm <file>         - delete file/directory
run <file.efi>    - run EFI program
boot <kernel>     - boot Linux kernel directly
ramdisk           - switch to RAM disk filesystem
usb               - switch to USB filesystem
rwrite <f> <text> - write text to RAM disk
passwd <pass>     - set telnet password
time              - show current time
clear             - clear screen
exit              - close window
```

## RAM disk workflow

1. Open **Disks** > press **R** to create 256MB FAT32 RAM disk
2. Open **Terminal** > `rwrite config.txt target=/dev/sda`
3. Boot Linux
4. In Linux:
```bash
# Read EFI variable to find RAM disk address
hexdump -C /sys/firmware/efi/efivars/dEFIantRamdisk-*
# Copy and mount (replace address from above)
dd if=/dev/mem bs=4096 skip=$((0xADDRESS/4096)) count=$((256*1024*1024/4096)) of=/tmp/rd.img
mount -o loop -t vfat /tmp/rd.img /mnt
cat /mnt/CONFIG.TXT
```

## License

MIT
