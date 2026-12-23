; FBLAST.COM - FOSSIL throughput test: waits for any byte, then sends
; 256 KB (1024 x 256-byte blocks, pattern 0..255 is replaced by 'A'..'Z'
; cycling) with fn 19h, then "END\r\n", flushes and exits.
        org 100h
        mov ah,04h
        xor dx,dx
        int 14h
        mov ah,02h            ; wait for go
        xor dx,dx
        int 14h
        ; build buffer
        mov di,buf
        mov cx,256
        mov al,'A'
.fill:  stosb
        inc al
        cmp al,'Z'+1
        jne .n
        mov al,'A'
.n:     loop .fill
        mov bp,1024           ; blocks
.blk:   mov si,0              ; offset into block
.part:  push ds
        pop es
        lea di,[buf+si]
        mov cx,256
        sub cx,si
        mov ah,19h
        xor dx,dx
        int 14h
        add si,ax
        cmp si,256
        jb .part
        dec bp
        jnz .blk
        mov si,endmsg
.e:     lodsb
        or al,al
        jz .f
        mov ah,01h
        xor dx,dx
        int 14h
        jmp .e
.f:     mov ah,08h
        xor dx,dx
        int 14h
        mov ax,4C00h
        int 21h
endmsg  db 'END',13,10,0
buf     times 256 db 0
