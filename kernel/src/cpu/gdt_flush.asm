[bits 64]

section .text
global gdt_flush
global tss_flush

; System V AMD64 ABI:
; rdi = const GdtPointer *ptr
; si  = code_sel (0x08)
; dx  = data_sel (0x10)
gdt_flush:
    lgdt [rdi]
    mov ax, dx
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    ; Far return to reload CS
    movzx rsi, si
    push rsi
    lea rax, [rel .reload_cs]
    push rax
    retfq

.reload_cs:
    ret

; di = tss_sel (0x28)
tss_flush:
    mov ax, di
    ltr ax
    ret
