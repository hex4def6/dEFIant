#include "efi.h"
#include "bootproto.h"

// ============================================================
// Linux Boot Protocol structures (Documentation/x86/boot.rst)
// ============================================================

// Setup header at offset 0x1F1 in bzImage
struct setup_header {
    uint8_t  setup_sects;        // 0x1F1
    uint16_t root_flags;         // 0x1F2
    uint32_t syssize;            // 0x1F4
    uint16_t ram_size;           // 0x1F8
    uint16_t vid_mode;           // 0x1FA
    uint16_t root_dev;           // 0x1FC
    uint16_t boot_flag;          // 0x1FE (0xAA55)
    uint16_t jump;               // 0x200
    uint32_t header;             // 0x202 ("HdrS")
    uint16_t version;            // 0x206
    uint32_t realmode_swtch;     // 0x208
    uint16_t start_sys_seg;      // 0x20C
    uint16_t kernel_version;     // 0x20E
    uint8_t  type_of_loader;     // 0x210
    uint8_t  loadflags;          // 0x211
    uint16_t setup_move_size;    // 0x212
    uint32_t code32_start;       // 0x214
    uint32_t ramdisk_image;      // 0x218
    uint32_t ramdisk_size;       // 0x21C
    uint32_t bootsect_kludge;    // 0x220
    uint16_t heap_end_ptr;       // 0x224
    uint8_t  ext_loader_ver;     // 0x226
    uint8_t  ext_loader_type;    // 0x227
    uint32_t cmd_line_ptr;       // 0x228
    uint32_t initrd_addr_max;    // 0x22C
    uint32_t kernel_alignment;   // 0x230
    uint8_t  relocatable_kernel; // 0x234
    uint8_t  min_alignment;      // 0x235
    uint16_t xloadflags;         // 0x236
    uint32_t cmdline_size;       // 0x238
    uint32_t hardware_subarch;   // 0x23C
    uint64_t hardware_subarch_data; // 0x240
    uint32_t payload_offset;     // 0x248
    uint32_t payload_length;     // 0x24C
    uint64_t setup_data;         // 0x250
    uint64_t pref_address;       // 0x258
    uint32_t init_size;          // 0x260
    uint32_t handover_offset;    // 0x264
} __attribute__((packed));

// E820 entry
struct e820_entry {
    uint64_t addr;
    uint64_t size;
    uint32_t type;    // 1=usable, 2=reserved, 3=ACPI reclaimable, 4=ACPI NVS, 5=unusable
} __attribute__((packed));

// boot_params (struct zero_page) — 4096 bytes
// Only the fields we need
struct boot_params {
    uint8_t  _front[0x1E8];            // 0x000 - 0x1E7
    uint8_t  e820_entries;             // 0x1E8
    uint8_t  _pad1[0x1F1 - 0x1E9];    // 0x1E9 - 0x1F0
    struct setup_header hdr;           // 0x1F1
    uint8_t  _pad2[0x2D0 - (0x1F1 + sizeof(struct setup_header))];
    struct e820_entry e820_table[128]; // 0x2D0
} __attribute__((packed));

// ============================================================
// Helpers
// ============================================================
static void bp_memcpy(void *dst, const void *src, UINTN n) {
    uint8_t *d = dst; const uint8_t *s = src;
    while (n--) *d++ = *s++;
}

static void bp_memset(void *dst, uint8_t val, UINTN n) {
    uint8_t *d = dst;
    while (n--) *d++ = val;
}

static UINTN bp_strlen(const char *s) {
    UINTN n = 0;
    while (*s++) n++;
    return n;
}

// Serial output for debugging after ExitBootServices
static void serial_char(char c) {
    // Write to BOTH serial ports so it shows in telnet AND file log
    while (!(inb(0x3FD) & 0x20));
    outb(0x3F8, (uint8_t)c);
    while (!(inb(0x2FD) & 0x20));
    outb(0x2F8, (uint8_t)c);
}

static void serial_str(const char *s) {
    while (*s) serial_char(*s++);
}

static void serial_hex(uint64_t val) {
    const char *h = "0123456789ABCDEF";
    serial_str("0x");
    int started = 0;
    for (int i = 60; i >= 0; i -= 4) {
        int nibble = (val >> i) & 0xF;
        if (nibble || started || i == 0) {
            serial_char(h[nibble]);
            started = 1;
        }
    }
}

// ============================================================
// UEFI memory type to E820 type conversion
// ============================================================
static uint32_t uefi_to_e820_type(uint32_t uefi_type) {
    switch (uefi_type) {
        case 1:  // EfiLoaderCode
        case 2:  // EfiLoaderData
        case 3:  // EfiBootServicesCode
        case 4:  // EfiBootServicesData
        case 7:  // EfiConventionalMemory
            return 1; // usable
        case 5:  // EfiRuntimeServicesCode
        case 6:  // EfiRuntimeServicesData
            return 1; // usable (Linux will figure out runtime from UEFI tables)
        case 9:  // EfiACPIReclaimMemory
            return 3; // ACPI reclaimable
        case 10: // EfiACPIMemoryNVS
            return 4; // ACPI NVS
        case 0:  // EfiReservedMemoryType
        case 8:  // EfiUnusableMemory
        case 11: // EfiMemoryMappedIO
        case 12: // EfiMemoryMappedIOPortSpace
        case 13: // EfiPalCode
        default:
            return 2; // reserved
    }
}

// ============================================================
// Build minimal identity-mapping page tables for 64-bit mode
// Needs: PML4 (1 page) + PDPT (1 page) + 4 PD pages = 6 pages
// Maps first 4GB with 2MB pages
// ============================================================
#define PT_PAGES 6
static uint64_t page_tables_phys;

static void build_page_tables(uint8_t *pt_mem) {
    bp_memset(pt_mem, 0, PT_PAGES * 4096);

    uint64_t *pml4 = (uint64_t *)pt_mem;
    uint64_t *pdpt = (uint64_t *)(pt_mem + 4096);
    // PD pages at pt_mem + 8192, +12288, +16384, +20480

    // PML4[0] -> PDPT
    pml4[0] = (page_tables_phys + 4096) | 0x03; // present + writable

    // PDPT[0..3] -> PD[0..3]
    for (int i = 0; i < 4; i++) {
        pdpt[i] = (page_tables_phys + 8192 + i * 4096) | 0x03;
    }

    // Each PD has 512 entries, each mapping 2MB
    for (int pd = 0; pd < 4; pd++) {
        uint64_t *pde = (uint64_t *)(pt_mem + 8192 + pd * 4096);
        for (int i = 0; i < 512; i++) {
            uint64_t phys = ((uint64_t)pd * 512 + i) * 0x200000ULL; // 2MB pages
            pde[i] = phys | 0x83; // present + writable + large page
        }
    }
}

// ============================================================
// Direct boot: ExitBootServices, setup, jump to kernel
// ============================================================
void direct_boot_linux(
    uint8_t *kernel_buf, UINTN kernel_size,
    uint8_t *initrd_buf, UINTN initrd_size,
    const char *cmdline,
    EFI_HANDLE image_handle,
    EFI_SYSTEM_TABLE *systab
) {
    EFI_BOOT_SERVICES *bs = systab->BootServices;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *con = systab->ConOut;
    #define DBGP(s) con->OutputString(con, s)
    CHAR16 _hbuf[20];
    #define DBGH(val) do { \
        uint64_t _v = (val); const char *_h = "0123456789ABCDEF"; \
        _hbuf[0]='0'; _hbuf[1]='x'; int _p=2, _s=60; \
        while (_s > 0 && !((_v >> _s) & 0xF)) _s -= 4; \
        for (; _s >= 0; _s -= 4) _hbuf[_p++] = _h[(_v >> _s) & 0xF]; \
        _hbuf[_p] = 0; con->OutputString(con, _hbuf); \
    } while(0)

    // Parse setup header
    struct setup_header *setup = (struct setup_header *)(kernel_buf + 0x1F1);
    if (setup->header != 0x53726448) {
        DBGP(u"ERR: No HdrS magic\r\n");
        return;
    }

    uint32_t setup_sects = setup->setup_sects;
    if (setup_sects == 0) setup_sects = 4;
    uint32_t kernel_offset = (setup_sects + 1) * 512;

    // The 64-bit entry is relative to the start of the protected-mode kernel
    // NOT an absolute address. It's at the load address + 0x200.
    uint64_t entry64_offset = 0x200; // offset within the loaded kernel

    DBGP(u"setup_sects="); DBGH(setup_sects); DBGP(u" offset="); DBGH(kernel_offset); DBGP(u"\r\n");
    DBGP(u"code32_start="); DBGH(setup->code32_start); DBGP(u" proto="); DBGH(setup->version); DBGP(u"\r\n");

    UINTN kernel_payload_size = kernel_size - kernel_offset;
    UINTN kernel_pages = (kernel_payload_size + 4095) / 4096;

    DBGP(u"payload="); DBGH(kernel_payload_size); DBGP(u" pages="); DBGH(kernel_pages); DBGP(u"\r\n");

    // Allocate kernel at preferred address (code32_start = 0x100000 typically)
    uint64_t kernel_dest = (uint64_t)setup->code32_start;
    if (kernel_dest == 0) kernel_dest = 0x100000;
    EFI_STATUS st = bs->AllocatePages(2, 2, kernel_pages, &kernel_dest);
    if (st != EFI_SUCCESS) {
        DBGP(u"WARN: alloc at "); DBGH(kernel_dest); DBGP(u" failed, trying any\r\n");
        st = bs->AllocatePages(0, 2, kernel_pages, &kernel_dest);
        if (st != EFI_SUCCESS) { DBGP(u"ERR: kernel alloc failed\r\n"); return; }
    }
    uint64_t entry64 = kernel_dest + entry64_offset;
    DBGP(u"kernel@"); DBGH(kernel_dest); DBGP(u" entry="); DBGH(entry64); DBGP(u"\r\n");

    // Allocate boot_params (1 page)
    uint64_t bp_addr = 0;
    st = bs->AllocatePages(0, 2, 1, &bp_addr);
    if (st != EFI_SUCCESS) { DBGP(u"ERR: bp alloc\r\n"); return; }

    // Allocate command line (1 page)
    uint64_t cmdline_addr = 0;
    st = bs->AllocatePages(0, 2, 1, &cmdline_addr);
    if (st != EFI_SUCCESS) { DBGP(u"ERR: cmdline alloc\r\n"); return; }

    // Allocate page tables
    uint64_t pt_alloc = 0;
    st = bs->AllocatePages(0, 2, PT_PAGES, &pt_alloc);
    if (st != EFI_SUCCESS) { DBGP(u"ERR: pt alloc\r\n"); return; }
    page_tables_phys = pt_alloc;

    DBGP(u"bp="); DBGH(bp_addr); DBGP(u" cmd="); DBGH(cmdline_addr);
    DBGP(u" pt="); DBGH(pt_alloc); DBGP(u"\r\n");

    // Allocate initrd
    uint64_t initrd_dest = 0;
    UINTN initrd_pages = 0;
    if (initrd_buf && initrd_size > 0) {
        initrd_pages = (initrd_size + 4095) / 4096;
        st = bs->AllocatePages(0, 2, initrd_pages, &initrd_dest);
        if (st != EFI_SUCCESS) { DBGP(u"ERR: initrd alloc failed\r\n"); return; }
        DBGP(u"initrd@"); DBGH(initrd_dest); DBGP(u" sz="); DBGH(initrd_size); DBGP(u"\r\n");
    }

    // Copy kernel payload to load address
    bp_memcpy((void *)(uintptr_t)kernel_dest, kernel_buf + kernel_offset, kernel_payload_size);

    // Copy initrd
    if (initrd_buf && initrd_size > 0) {
        bp_memcpy((void *)(uintptr_t)initrd_dest, initrd_buf, initrd_size);
    }

    // Copy command line
    UINTN cmdline_len = bp_strlen(cmdline);
    bp_memcpy((void *)(uintptr_t)cmdline_addr, cmdline, cmdline_len + 1);

    // Build boot_params
    struct boot_params *bp = (struct boot_params *)(uintptr_t)bp_addr;
    bp_memset(bp, 0, 4096);

    // Copy setup header from kernel
    bp_memcpy(&bp->hdr, setup, sizeof(struct setup_header));

    // Override fields
    bp->hdr.type_of_loader = 0xFF;     // "other" loader
    bp->hdr.loadflags |= 0x01;         // LOADED_HIGH (kernel loaded above 1MB)
    bp->hdr.loadflags &= ~0x20;        // clear QUIET_FLAG to see messages
    bp->hdr.cmd_line_ptr = (uint32_t)cmdline_addr;
    bp->hdr.cmdline_size = (uint32_t)cmdline_len;
    // Will be updated after ExitBootServices when we know the final address
    // bp->hdr.code32_start updated below

    if (initrd_buf && initrd_size > 0) {
        bp->hdr.ramdisk_image = (uint32_t)initrd_dest;
        bp->hdr.ramdisk_size = (uint32_t)initrd_size;
    }

    // Build page tables
    build_page_tables((uint8_t *)(uintptr_t)pt_alloc);

    DBGP(u"All allocated, calling ExitBootServices...\r\n");

    // ---- Get memory map and ExitBootServices ----
    static uint8_t mmap_buf[8192];
    UINTN mmap_size = sizeof(mmap_buf);
    UINTN map_key, desc_size;
    uint32_t desc_ver;

    // May need to retry since GetMemoryMap can change the map
    DBGP(u"Calling ExitBootServices...\r\n");

    // CRITICAL: Nothing that allocates memory (including ConOut->OutputString)
    // can happen between GetMemoryMap and ExitBootServices.
    // First call GetMemoryMap to get the size, then call again + ExitBootServices.
    for (int retry = 0; retry < 5; retry++) {
        mmap_size = sizeof(mmap_buf);
        EFI_STATUS st = bs->GetMemoryMap(&mmap_size, (EFI_MEMORY_DESCRIPTOR *)mmap_buf,
                                          &map_key, &desc_size, &desc_ver);
        if (st != EFI_SUCCESS) continue;

        // IMMEDIATELY call ExitBootServices — no UEFI calls between here!
        st = bs->ExitBootServices(image_handle, map_key);
        if (st == EFI_SUCCESS) goto exited;
        // If it failed, the map changed — retry
    }
    // Failed — fall back to EFI stub
    DBGP(u"ExitBootServices FAILED\r\n");
    return;

exited:
    // ---- No more UEFI boot services from here ----
    // Serial port 0x3F8 is still available for debug output

    serial_str("\r\ndEFIant: Boot services exited\r\n");

    // Copy kernel to a safe address.
    // code32_start is 0x100000 but that overlaps our PE image at 0x400000!
    // The kernel is relocatable (setup->relocatable_kernel), so use 16MB instead.
    uint64_t final_kernel_addr = 0x1000000; // 16MB — safe, above our PE image
    serial_str("Copying kernel to ");
    serial_hex(final_kernel_addr);
    serial_str(" (");
    serial_hex(kernel_payload_size);
    serial_str(" bytes)\r\n");
    bp_memcpy((void *)(uintptr_t)final_kernel_addr,
              (void *)(uintptr_t)kernel_dest,
              kernel_payload_size);
    entry64 = final_kernel_addr + 0x200; // 64-bit entry point
    // Update boot_params to reflect actual load address
    bp->hdr.code32_start = (uint32_t)final_kernel_addr;
    serial_str("Entry64: ");
    serial_hex(entry64);
    serial_str("\r\n");

    serial_str("Kernel copied. Building E820...\r\n");

    // Build E820 map from UEFI memory map
    int e820_count = 0;
    uint8_t *ptr = mmap_buf;
    while (ptr < mmap_buf + mmap_size && e820_count < 128) {
        EFI_MEMORY_DESCRIPTOR *d = (EFI_MEMORY_DESCRIPTOR *)ptr;
        uint64_t start = d->PhysicalStart;
        uint64_t size = d->NumberOfPages * 4096;
        uint32_t type = uefi_to_e820_type(d->Type);

        // Try to merge with previous entry if same type and contiguous
        if (e820_count > 0) {
            struct e820_entry *prev = &bp->e820_table[e820_count - 1];
            if (prev->type == type && prev->addr + prev->size == start) {
                prev->size += size;
                ptr += desc_size;
                continue;
            }
        }

        bp->e820_table[e820_count].addr = start;
        bp->e820_table[e820_count].size = size;
        bp->e820_table[e820_count].type = type;
        e820_count++;
        ptr += desc_size;
    }
    bp->e820_entries = (uint8_t)e820_count;

    serial_str("E820 entries: ");
    serial_hex(e820_count);
    serial_str("\r\n");

    serial_str("Kernel at: ");
    serial_hex(kernel_dest);
    serial_str(" entry64: ");
    serial_hex(entry64);
    serial_str("\r\n");

    if (initrd_dest) {
        serial_str("Initrd at: ");
        serial_hex(initrd_dest);
        serial_str(" size: ");
        serial_hex(initrd_size);
        serial_str("\r\n");
    }

    serial_str("Cmdline: ");
    serial_str(cmdline);
    serial_str("\r\n");

    serial_str("Jumping to kernel...\r\n");

    // ---- Jump to 64-bit kernel entry ----
    // RSI = physical address of boot_params
    // CR3 = our identity-mapped page tables
    // We're already in 64-bit long mode (UEFI runs in long mode)
    // Disable interrupts, load new CR3, jump

    // Jump to kernel entry.
    // Don't switch CR3 — UEFI's page tables already identity-map all memory.
    // The kernel will set up its own page tables immediately.
    // Store values in static memory to survive register clearing.
    static volatile uint64_t jmp_entry;
    static volatile uint64_t jmp_rsi;
    jmp_entry = entry64;
    jmp_rsi = bp_addr;

    serial_str("jmp_entry=");
    serial_hex(jmp_entry);
    serial_str(" jmp_rsi=");
    serial_hex(jmp_rsi);
    serial_str("\r\n");

    __asm__ volatile(
        "cli\n"
        "mov %0, %%rsi\n"    // RSI = boot_params
        "mov %1, %%rax\n"    // RAX = entry point
        "xor %%rbx, %%rbx\n"
        "xor %%rcx, %%rcx\n"
        "xor %%rdx, %%rdx\n"
        "xor %%rdi, %%rdi\n"
        "xor %%rbp, %%rbp\n"
        "xor %%r8, %%r8\n"
        "xor %%r9, %%r9\n"
        "xor %%r10, %%r10\n"
        "xor %%r11, %%r11\n"
        "xor %%r12, %%r12\n"
        "xor %%r13, %%r13\n"
        "xor %%r14, %%r14\n"
        "xor %%r15, %%r15\n"
        "jmp *%%rax\n"
        :
        : "m"(jmp_rsi), "m"(jmp_entry)
        : "memory", "rax", "rsi"
    );

    // Never reached
    __builtin_unreachable();
}
