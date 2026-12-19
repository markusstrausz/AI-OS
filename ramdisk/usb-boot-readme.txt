USB Boot Guide for AI-OS v0.7
==============================
1. Flash build\ai-os.iso to a USB drive:
   - Windows: Use Rufus ("DD Image" mode) or balenaEtcher.
   - Linux/macOS: sudo dd if=build/ai-os.iso of=/dev/sdX bs=4M status=progress

2. Booting on real PC:
   - UEFI Mode (recommended): Boots via \EFI\BOOT\BOOTX64.EFI.
     (Disable Secure Boot in BIOS/UEFI firmware if enabled.)
   - Legacy BIOS / CSM Mode: Boots via Limine MBR/GPT stages.

3. Pure RAM Execution:
   - Kernel, Userland ELF binaries, and initrd.tar are loaded into
     RAM by Limine at boot time. Once the Desktop GUI appears, AI-OS
     operates completely inside RAM.
