; FWATCH.COM - enables the FOSSIL watchdog and waits for input forever.
; When the caller hangs up, DOSBox must exit (fn 14h semantics).
        org 100h
        mov ah,04h
        xor dx,dx
        int 14h
        mov ax,1401h          ; watchdog on
        xor dx,dx
        int 14h
        mov si,msg
.s:     lodsb
        or al,al
        jz .w
        mov ah,01h
        xor dx,dx
        int 14h
        jmp .s
.w:     mov ah,02h
        xor dx,dx
        int 14h
        jmp .w
msg     db 'WATCHING',13,10,0
