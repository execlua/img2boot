; Stage 1: the 512-byte boot sector.
; Loads the header sector (LBA 1) to 0x7E00 and the kernel (LBA 2+) to 0x8000,
; then jumps to the kernel with the BIOS boot drive in DL.
; KERNEL_SECTORS is passed in by the Makefile, which builds the kernel first.
bits 16
org 0x7C00

    jmp short start
    nop
    times 0x5A-($-$$) db 0      ; some BIOSes scribble a BPB here on USB sticks

start:
    cli
    cld
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00
    sti
    jmp 0:.go
.go:
    mov [drive], dl
    mov ah, 0x41                ; are LBA disk reads supported?
    mov bx, 0x55AA
    int 0x13
    jc fail
    cmp bx, 0xAA55
    jne fail
    test cl, 1                  ; ...and specifically the packet interface
    jz fail

    mov bp, 5                   ; retries
.read:
    mov si, dap
    mov dl, [drive]
    mov ah, 0x42
    int 0x13
    jnc loaded
    xor ah, ah
    mov dl, [drive]
    int 0x13
    dec bp
    jnz .read
fail:
    mov si, msg
.p: lodsb
    test al, al
    jz .halt
    mov ah, 0x0E
    mov bx, 7
    int 0x10
    jmp .p
.halt:
    hlt
    jmp .halt
loaded:
    mov dl, [drive]
    jmp 0:0x8000

drive: db 0
msg:   db "Boot disk read error", 0
align 4
dap:   db 16, 0
       dw KERNEL_SECTORS + 1
       dw 0x7E00, 0
       dq 1

    times 446-($-$$) db 0
    ; One active partition so picky BIOSes accept the disk. Size set by img2boot.
    db 0x80, 0xFE,0xFF,0xFF, 0xDA, 0xFE,0xFF,0xFF
    dd 1, 0
    times 510-($-$$) db 0
    dw 0xAA55
