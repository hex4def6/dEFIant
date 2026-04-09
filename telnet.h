#pragma once
#include "efi.h"

// Initialize the telnet server (call once at startup)
void telnet_init(EFI_SYSTEM_TABLE *st, EFI_BOOT_SERVICES *bs);

// Poll for telnet activity (call in main loop)
void telnet_poll(void);

// Check if telnet is running
bool telnet_active(void);

// Set/check password
void telnet_set_password(const char *pw);
