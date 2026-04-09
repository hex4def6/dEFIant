CC = /c/msys64/mingw64/bin/x86_64-w64-mingw32-gcc.exe
OBJCOPY = /c/msys64/mingw64/bin/objcopy.exe
CFLAGS = -ffreestanding -nostdlib -mno-red-zone -mno-stack-arg-probe \
         -fno-stack-protector -Wall -Wextra -O2 \
         -target x86_64-unknown-windows-gnu

all: BOOTX64.EFI

main.o: main.c efi.h
	$(CC) $(CFLAGS) -c main.c -o main.o

BOOTX64.EFI: main.o
	$(CC) -nostdlib -Wl,--subsystem,10 -Wl,--entry,efi_main \
		-Wl,--image-base,0x400000 -e efi_main \
		-o BOOTX64.EFI main.o

clean:
	rm -f main.o BOOTX64.EFI

run: BOOTX64.EFI
	powershell.exe -Command "Copy-Item 'C:\\Program Files\\qemu\\share\\edk2-i386-vars.fd' -Destination 'OVMF_VARS.fd' -Force"
	cp BOOTX64.EFI virtual_usb/EFI/BOOT/BOOTX64.EFI
	cp BOOTX64.EFI virtual_usb/OS.EFI
	powershell.exe -Command "Start-Process -FilePath 'C:\\Program Files\\qemu\\qemu-system-x86_64.exe' -ArgumentList '-drive if=pflash,format=raw,readonly=on,file=\"C:\\Program Files\\qemu\\share\\edk2-x86_64-code.fd\" -drive if=pflash,format=raw,file=OVMF_VARS.fd -m 512 -vga std -serial file:qemu_serial.log -net none -drive file=fat:rw:virtual_usb,format=raw,media=disk' -NoNewWindow"
