#!/bin/bash
set -e

CC=x86_64-w64-mingw32-gcc
CFLAGS="-ffreestanding -nostdlib -mno-red-zone -mno-stack-arg-probe -fno-stack-protector -std=c11 -Wall -O2"

# Check for cross-compiler
if ! command -v $CC &>/dev/null; then
    echo "Error: $CC not found. Install with:"
    echo "  sudo apt-get install gcc-mingw-w64-x86-64"
    exit 1
fi

echo "Compiling..."
$CC $CFLAGS -c main.c -o main.o
$CC $CFLAGS -c bootproto.c -o bootproto.o
$CC $CFLAGS -c telnet.c -o telnet.o

echo "Linking BOOTX64.EFI..."
$CC -nostdlib -Wl,--subsystem,10 -Wl,--entry,efi_main -Wl,--image-base,0x400000 \
    -e efi_main -o BOOTX64.EFI main.o bootproto.o telnet.o

echo "Built BOOTX64.EFI ($(du -h BOOTX64.EFI | cut -f1))"

# Build disk image if requested
if [[ "$1" == "--img" || "$1" == "-i" ]]; then
    echo "Building defiant.img..."

    IMG=defiant.img
    IMG_SIZE_MB=64
    # EFI partition starts at 2048 sectors (1 MiB) offset
    PART_OFFSET=$((2048 * 512))

    # Create blank image
    dd if=/dev/zero of=$IMG bs=1M count=$IMG_SIZE_MB status=none

    # GPT partition table with one EFI System Partition
    parted -s $IMG mklabel gpt
    parted -s $IMG mkpart ESP fat32 2048s 100%
    parted -s $IMG set 1 esp on

    # Format the EFI partition inside the image using mtools @@offset syntax
    mformat -i ${IMG}@@${PART_OFFSET} -F -v "DEFIANT" ::
    mmd    -i ${IMG}@@${PART_OFFSET} ::/EFI
    mmd    -i ${IMG}@@${PART_OFFSET} ::/EFI/BOOT
    mcopy  -i ${IMG}@@${PART_OFFSET} BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI

    echo "Built $IMG ($(du -h $IMG | cut -f1)) — flash with Balena Etcher or:"
    echo "  sudo dd if=$IMG of=/dev/sdX bs=1M status=progress"
fi
