; SPDX-License-Identifier: MIT
; XUB INT 13h integration probe; assembled for the original 8086 ISA.

bits 16
cpu 8086
org 0x7c00

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7c00
    sti
    mov [drive], dl
    mov byte [0x500], 1
    ; Read two sectors across a physical track boundary.
    mov bx, 0x6000
    mov cx, 17
    xor dh, dh
    mov ax, 0x0202
    int 0x13
    jc failed
    cmp byte [0x6000], 16
    jne failed
    cmp byte [0x6200], 17
    jne failed
    mov byte [0x500], 2
    ; Write the same two sectors with a new pattern.
    mov di, 0x6000
    mov ax, 0x5aa5
    mov cx, 512
    rep stosw
    mov bx, 0x6000
    mov cx, 17
    xor dh, dh
    mov dl, [drive]
    mov ax, 0x0302
    int 0x13
    jc rejected
    cmp byte [expect_read_only], 0
    jne failed
    mov byte [0x500], 3
    ; Read back into a different buffer and compare every word.
    mov bx, 0x6400
    mov cx, 17
    xor dh, dh
    mov dl, [drive]
    mov ax, 0x0202
    int 0x13
    jc failed
    mov si, 0x6000
    mov di, 0x6400
    mov cx, 512
    repe cmpsw
    jne failed
    jmp success
rejected:
    cmp byte [expect_read_only], 1
    jne failed
    mov bx, 0x6400
    mov cx, 17
    xor dh, dh
    mov dl, [drive]
    mov ax, 0x0202
    int 0x13
    jc failed
    cmp byte [0x6400], 16
    jne failed
    cmp byte [0x6600], 17
    jne failed
success:
    mov byte [0x500], 0xa5
    jmp done
failed:
    mov [0x502], ax
    mov byte [0x501], 0xff
done:
    cli
    hlt
    jmp done
drive: db 0
times 509-($-$$) db 0
expect_read_only: db 0
dw 0xaa55
