$ErrorActionPreference = "Stop"
$env:PATH = "C:\msys64\mingw64\bin;" + $env:PATH

# Compile C source
Write-Host "Compiling main.c..."
& gcc -ffreestanding -nostdlib -mno-red-zone -fno-stack-protector -std=c11 -Wall -O2 -c main.c -o main.o
if ($LASTEXITCODE -ne 0) { throw "Compilation of main.c failed" }

Write-Host "Compiling bootproto.c..."
& gcc -ffreestanding -nostdlib -mno-red-zone -mno-stack-arg-probe -fno-stack-protector -std=c11 -Wall -O2 -c bootproto.c -o bootproto.o
if ($LASTEXITCODE -ne 0) { throw "Compilation of bootproto.c failed" }

Write-Host "Compiling telnet.c..."
& gcc -ffreestanding -nostdlib -mno-red-zone -mno-stack-arg-probe -fno-stack-protector -std=c11 -Wall -O2 -c telnet.c -o telnet.o
if ($LASTEXITCODE -ne 0) { throw "Compilation of telnet.c failed" }

# Link into UEFI PE binary
Write-Host "Linking BOOTX64.EFI..."
& gcc -nostdlib "-Wl,--subsystem,10" "-Wl,--entry,efi_main" "-Wl,--image-base,0x400000" -e efi_main -o BOOTX64.EFI main.o bootproto.o telnet.o
if ($LASTEXITCODE -ne 0) { throw "Link failed" }

# Setup Virtual USB structure
Write-Host "Setting up Virtual USB..."
$usbDir = "virtual_usb"
$bootDir = "$usbDir\EFI\BOOT"
if (-not (Test-Path $bootDir)) {
    New-Item -ItemType Directory -Force -Path $bootDir | Out-Null
}
Copy-Item "BOOTX64.EFI" -Destination "$bootDir\BOOTX64.EFI" -Force
Copy-Item "BOOTX64.EFI" -Destination "$usbDir\OS.EFI" -Force

# Find QEMU
$qemuBin = "qemu-system-x86_64"
if (Test-Path "C:\Program Files\qemu\qemu-system-x86_64.exe") {
    $qemuBin = "C:\Program Files\qemu\qemu-system-x86_64.exe"
}

Write-Host "Launching QEMU..."
Copy-Item "C:\Program Files\qemu\share\edk2-i386-vars.fd" -Destination "OVMF_VARS.fd" -Force
Start-Process -FilePath $qemuBin -ArgumentList "-drive if=pflash,format=raw,readonly=on,file=`"C:\Program Files\qemu\share\edk2-x86_64-code.fd`" -drive if=pflash,format=raw,file=OVMF_VARS.fd -m 1024 -vga std -serial telnet:localhost:4567,server,nowait -serial file:qemu_serial.log -monitor telnet:localhost:4568,server,nowait -net none -drive file=fat:rw:$usbDir,format=raw,media=disk" -NoNewWindow
