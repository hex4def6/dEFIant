#pragma once
#include "efi.h"

// Boot the Linux kernel directly via the Linux boot protocol (no EFI stub).
// This calls ExitBootServices and does not return.
// kernel_buf: raw vmlinuz/bzImage in memory
// kernel_size: size of kernel image
// initrd_buf: raw initramfs in memory (or NULL)
// initrd_size: size of initrd
// cmdline: ASCII kernel command line
void direct_boot_linux(
    uint8_t *kernel_buf, UINTN kernel_size,
    uint8_t *initrd_buf, UINTN initrd_size,
    const char *cmdline,
    EFI_HANDLE image_handle,
    EFI_SYSTEM_TABLE *systab
);
