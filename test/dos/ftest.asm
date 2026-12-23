; FTEST.COM - FOSSIL functional test (built-in DOSBox FOSSIL)
; Also checks DCD, chaining of non-FOSSIL ports, peek and block read.
; Prints results to screen and to the port. Protocol for the harness:
;   door sends "READY <ident>\r\n", then echoes every byte received,
;   upper-cased via fn 02h/01h, until it receives 'Q'. Then it sends
;   block-written "BYE\r\n", flushes, deinits and exits with errorlevel 0.
; nasm -f bin -o FTEST.COM ftest.asm
        org 100h
start:
        ; 1. signature at INT 14h vector + 6
        xor ax,ax
        mov es,ax
        les bx,[es:14h*4]
        cmp word [es:bx+6],1954h
        jne fail_sig
        mov dx,msg_sig
        call puts
        ; 2. init port 0
        mov ah,04h
        xor dx,dx
        xor bx,bx
        int 14h
        cmp ax,1954h
        jne fail_init
        mov dx,msg_init
        call puts
        ; status: AL bit 3 always set, bit 7 = DCD (caller connected)
        mov ah,03h
        xor dx,dx
        int 14h
        and al,88h
        cmp al,88h
        jne fail_stat
        ; COM2 is not a FOSSIL port here: init must be passed to the BIOS
        mov ah,04h
        mov dx,1
        int 14h
        cmp ax,1954h
        je fail_chain
        ; 3. driver info
        push ds
        pop es
        mov di,info
        mov cx,19
        mov ah,1Bh
        xor dx,dx
        int 14h
        cmp ax,19
        jne fail_info
        ; send "READY " + ident via fn 01h
        mov si,msg_ready
        call port_puts
        push ds
        lds si,[info+4]
.id:    lodsb
        or al,al
        jz .idend
        mov ah,01h
        xor dx,dx
        int 14h
        jmp .id
.idend: pop ds
        mov si,crlf
        call port_puts
        ; 4. echo loop
.echo:  mov ah,02h
        xor dx,dx
        int 14h
        cmp al,'Q'
        je .done
        cmp al,'a'
        jb .send
        cmp al,'z'
        ja .send
        sub al,20h
.send:  mov ah,01h
        xor dx,dx
        int 14h
        jmp .echo
.done:  ; 5. wait for 5 bytes via status polling, peek, then block read
.poll:  mov ah,03h
        xor dx,dx
        int 14h
        test ah,01h
        jz .poll
        mov ah,0Ch           ; peek must return 'A' and leave it queued
        xor dx,dx
        int 14h
        cmp ax,'A'
        jne fail_peek
        xor si,si            ; collect 5 bytes with fn 18h
.rd:    push ds
        pop es
        lea di,[rbuf+si]
        mov cx,5
        sub cx,si
        mov ah,18h
        xor dx,dx
        int 14h
        add si,ax
        cmp si,5
        jb .rd
        cmp word [rbuf],'AB'
        jne fail_peek
        cmp word [rbuf+2],'CD'
        jne fail_peek
        cmp byte [rbuf+4],'E'
        jne fail_peek
        mov ah,0Ch           ; now empty
        xor dx,dx
        int 14h
        cmp ax,0FFFFh
        jne fail_peek
        ; 6. block write + flush + status
        push ds
        pop es
        mov di,msg_bye
        mov cx,msg_bye_len
        mov ah,19h
        xor dx,dx
        int 14h
        cmp ax,msg_bye_len
        jne fail_blk
        mov ah,08h
        xor dx,dx
        int 14h
        mov ah,03h
        xor dx,dx
        int 14h
        test ah,40h          ; TSRE: all sent
        jz fail_flush
        mov ah,05h
        xor dx,dx
        int 14h
        mov dx,msg_ok
        call puts
        mov ax,4C00h
        int 21h

fail_sig:  mov dx,err_sig
           jmp fail
fail_init: mov dx,err_init
           jmp fail
fail_info: mov dx,err_info
           jmp fail
fail_blk:  mov dx,err_blk
           jmp fail
fail_stat: mov dx,err_stat
           jmp fail
fail_chain: mov dx,err_chain
           jmp fail
fail_peek: mov dx,err_peek
           jmp fail
fail_flush: mov dx,err_flush
fail:   call puts
        mov ax,4C01h
        int 21h

puts:   mov ah,09h
        int 21h
        ret
port_puts:                    ; DS:SI asciiz -> port 0 via fn 01h
        lodsb
        or al,al
        jz .r
        mov ah,01h
        xor dx,dx
        int 14h
        jmp port_puts
.r:     ret

msg_sig   db 'FOSSIL signature found',13,10,'$'
msg_init  db 'FOSSIL init OK',13,10,'$'
msg_ok    db 'FTEST PASSED',13,10,'$'
err_sig   db 'FAIL: no FOSSIL signature',13,10,'$'
err_init  db 'FAIL: init',13,10,'$'
err_info  db 'FAIL: driver info',13,10,'$'
err_blk   db 'FAIL: block write',13,10,'$'
err_flush db 'FAIL: flush',13,10,'$'
err_stat  db 'FAIL: status/DCD',13,10,'$'
err_chain db 'FAIL: COM2 not chained to BIOS',13,10,'$'
err_peek  db 'FAIL: peek/block read',13,10,'$'
rbuf      times 8 db 0
msg_ready db 'READY ',0
crlf      db 13,10,0
msg_bye   db 'BYE',13,10
msg_bye_len equ $-msg_bye
info      times 19 db 0
