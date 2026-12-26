; Stage 2 entry: switch to 32-bit protected mode and call the C++ kernel.
; Also provides bios_call(), which drops to real mode to run a BIOS interrupt.
section .entry
extern kmain, __bss_start, __bss_end
global _start, bios_call

bits 16
_start:
    cli
    mov [drive], dl
    lgdt [gdtr]
    mov eax, cr0
    or al, 1
    mov cr0, eax
    jmp dword 0x08:.pm
bits 32
.pm:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov esp, 0x7C00
    cld
    mov edi, __bss_start
    mov ecx, __bss_end
    sub ecx, edi
    xor eax, eax
    rep stosb
    movzx eax, byte [drive]
    push eax
    call kmain
.hang:
    cli
    hlt
    jmp .hang

; void bios_call(int num, Regs* r)   (cdecl). The stack lives below 0x7C00 with
; a zero base in both modes, so ESP stays valid across the switch.
bios_call:
    pushad
    mov al, [esp+36]
    mov [.num], al
    mov esi, [esp+40]
    mov [regsp], esi
    sub esp, 40
    mov edi, esp
    mov ecx, 10
    cld
    rep movsd
    mov eax, cr0                ; paging off (memory is identity mapped)
    and eax, 0x7FFFFFFF
    mov cr0, eax
    lidt [rm_idtr]
    jmp 0x18:.pm16
bits 16
.pm16:
    mov ax, 0x20
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov eax, cr0
    and al, 0xFE
    mov cr0, eax
    jmp 0:.rm
.rm:
    xor ax, ax
    mov ds, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    popad
    pop es
    pop ds
    popfd                       ; IF is set in here, so interrupts come on
    db 0xCD
.num: db 0
    pushfd
    cli
    push ds
    push es
    pushad
    xor ax, ax
    mov ds, ax
    lgdt [gdtr]
    mov eax, cr0
    or al, 1
    mov cr0, eax
    jmp dword 0x08:.back
bits 32
.back:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    movzx esp, sp
    cld
    mov esi, esp
    mov edi, [regsp]
    mov ecx, 10
    rep movsd
    add esp, 40
    popad
    ret

align 8
gdt:
    dq 0
    dq 0x00CF9A000000FFFF       ; 08 code32 flat
    dq 0x00CF92000000FFFF       ; 10 data32 flat
    dq 0x00009A000000FFFF       ; 18 code16
    dq 0x000092000000FFFF       ; 20 data16
gdtr:    dw $-gdt-1
         dd gdt
rm_idtr: dw 0x3FF
         dd 0
regsp:   dd 0
drive:   db 0
