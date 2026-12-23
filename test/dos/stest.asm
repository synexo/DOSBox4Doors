; STEST.COM - SHARE / file locking test, run in two DOSBox instances
; that mount the same directory as C: (see test/share_test.py).
;   STEST H   node A: open TEST.DAT deny-write, lock 100..199, create A.RDY,
;             wait for A.GO, unlock, close, create A.DON
;   STEST C   node B: run the checks against node A, write one line per
;             check to C:\B.OUT, create B.DON
;   STEST N   increment the dword in COUNT.DAT 500 times under a 5Ch lock
; Errorlevel 0 = all expectations met.
; nasm -f bin -o STEST.COM stest.asm
        org 100h

%macro OK 1                    ; last call must have succeeded (CF=0)
        mov bx,%1
        call exp_ok
%endmacro
%macro ERR 2                   ; last call must have failed with AX=%2
        mov bx,%1
        mov cx,%2
        call exp_err
%endmacro

start:  mov si,81h
.skip:  lodsb
        cmp al,' '
        je .skip
        and al,0DFh
        cmp al,'H'
        je hold
        cmp al,'C'
        je checks
        cmp al,'N'
        je count
        mov dx,usage
        mov ah,9
        int 21h
        mov ax,4C02h
        int 21h

; ------------------------------------------------------------ node A --
hold:   mov ax,3D22h           ; read/write, deny write
        mov dx,fn_test
        int 21h
        jc hfail
        mov [h1],ax
        mov ax,5C00h           ; lock 100..199
        mov bx,[h1]
        xor cx,cx
        mov dx,100
        xor si,si
        mov di,100
        int 21h
        jc hfail
        mov dx,fn_ardy
        call touch
        mov dx,fn_ago
        call wait_file
        mov ax,5C01h
        mov bx,[h1]
        xor cx,cx
        mov dx,100
        xor si,si
        mov di,100
        int 21h
        jc hfail
        mov ah,3Eh
        mov bx,[h1]
        int 21h
        mov dx,fn_adon
        call touch
        mov ax,4C00h
        int 21h
hfail:  mov dx,fn_adon
        call touch
        mov ax,4C01h
        int 21h

; ------------------------------------------------------------ node B --
checks: mov ah,3Ch             ; result file
        xor cx,cx
        mov dx,fn_bout
        int 21h
        mov [hout],ax

        mov ax,3D40h           ; 1 read, deny none: allowed (A denies write)
        mov dx,fn_test
        int 21h
        OK 1
        mov [h1],ax
        mov ax,3D42h           ; 2 read/write: A denies write
        mov dx,fn_test
        int 21h
        ERR 2,20h
        mov bx,[h1]            ; 3 read inside A's lock
        mov dx,100
        call seek
        mov ah,3Fh
        mov bx,[h1]
        mov cx,10
        mov dx,buf
        int 21h
        ERR 3,21h
        mov bx,[h1]            ; 4 read outside the lock
        xor dx,dx
        call seek
        mov ah,3Fh
        mov bx,[h1]
        mov cx,10
        mov dx,buf
        int 21h
        OK 4
        mov ax,5C00h           ; 5 lock overlapping A's lock
        mov bx,[h1]
        xor cx,cx
        mov dx,150
        xor si,si
        mov di,10
        int 21h
        ERR 5,21h
        mov ax,5C00h           ; 6 lock a free region
        mov bx,[h1]
        xor cx,cx
        mov dx,300
        xor si,si
        mov di,10
        int 21h
        OK 6
        mov ax,5C01h           ; 7 unlock with a different length
        mov bx,[h1]
        xor cx,cx
        mov dx,300
        xor si,si
        mov di,5
        int 21h
        ERR 7,21h
        mov ax,5C01h           ; 8 unlock exactly
        mov bx,[h1]
        xor cx,cx
        mov dx,300
        xor si,si
        mov di,10
        int 21h
        OK 8
        mov ah,41h             ; 9 delete an open file
        mov dx,fn_test
        int 21h
        ERR 9,05h
        mov ax,1000h           ; 10 SHARE installed?
        int 2Fh
        cmp al,0FFh
        je .s10
        stc
        mov ax,0
        jmp .s10b
.s10:   clc
.s10b:  OK 10
        mov ah,3Ch             ; 11 create (truncate) a file A denies write
        xor cx,cx
        mov dx,fn_test
        int 21h
        ERR 11,20h
        mov ax,6C00h           ; 12 extended open, replace/create
        mov bx,0042h
        xor cx,cx
        mov dx,0012h
        mov si,fn_test
        int 21h
        ERR 12,20h
        mov ax,4202h           ; 13 size still 1024 (nothing truncated)
        mov bx,[h1]
        xor cx,cx
        xor dx,dx
        int 21h
        cmp ax,1024
        je .s13
        stc
        jmp .s13b
.s13:   clc
.s13b:  OK 13
        mov ax,3D12h           ; 14 OTHER.DAT deny all
        mov dx,fn_other
        int 21h
        OK 14
        mov [h2],ax
        mov ax,3D40h           ; 15 second open, same process
        mov dx,fn_other
        int 21h
        ERR 15,20h
        mov ah,3Eh             ; 16 after close it opens again
        mov bx,[h2]
        int 21h
        mov ax,3D40h
        mov dx,fn_other
        int 21h
        OK 16
        mov bx,ax
        mov ah,3Eh
        int 21h
        mov ah,3Eh             ; close our TEST.DAT handle
        mov bx,[h1]
        int 21h
        mov dx,fn_ago          ; release node A and wait for it
        call touch
        mov dx,fn_adon
        call wait_file
        mov ax,3D12h           ; 17 now deny-all works
        mov dx,fn_test
        int 21h
        OK 17
        mov bx,ax
        mov ah,3Eh
        int 21h
        mov ah,41h             ; 18 and delete works
        mov dx,fn_test
        int 21h
        OK 18

        mov ah,3Eh
        mov bx,[hout]
        int 21h
        mov dx,fn_bdon
        call touch
        mov al,[failed]
        mov ah,4Ch
        int 21h

; ------------------------------------------------------------- count --
count:  mov ax,3D42h           ; read/write, deny none
        mov dx,fn_count
        int 21h
        jc .fail
        mov [h1],ax
        mov bp,500
.loop:  mov ax,5C00h
        mov bx,[h1]
        xor cx,cx
        xor dx,dx
        xor si,si
        mov di,4
        int 21h
        jnc .locked
        cmp ax,21h
        jne .fail
        mov ax,1680h           ; give up the time slice and retry
        int 2Fh
        jmp .loop
.locked:
        mov bx,[h1]
        xor dx,dx
        call seek
        mov ah,3Fh
        mov bx,[h1]
        mov cx,4
        mov dx,buf
        int 21h
        jc .fail
        add word [buf],1
        adc word [buf+2],0
        mov bx,[h1]
        xor dx,dx
        call seek
        mov ah,40h
        mov bx,[h1]
        mov cx,4
        mov dx,buf
        int 21h
        jc .fail
        mov ax,5C01h
        mov bx,[h1]
        xor cx,cx
        xor dx,dx
        xor si,si
        mov di,4
        int 21h
        jc .fail
        dec bp
        jnz .loop
        mov ah,3Eh
        mov bx,[h1]
        int 21h
        mov ax,4C00h
        int 21h
.fail:  mov ax,4C01h
        int 21h

; ----------------------------------------------------------- helpers --
seek:   mov ax,4200h           ; BX handle, DX offset (<64K)
        xor cx,cx
        int 21h
        ret

touch:  mov ah,3Ch             ; DS:DX = name
        xor cx,cx
        int 21h
        jc .r
        mov bx,ax
        mov ah,3Eh
        int 21h
.r:     ret

wait_file:                     ; DS:DX = name; poll until it exists
        push dx
.w:     pop dx
        push dx
        mov ax,4300h
        int 21h
        jnc .done
        mov ax,1680h
        int 2Fh
        jmp .w
.done:  pop dx
        ret

exp_ok: jc exp_bad
        jmp exp_good
exp_err:
        jnc exp_bad
        cmp ax,cx
        jne exp_bad
exp_good:
        push ax
        call stepno
        mov si,s_ok
        call outs
        pop ax
        ret
exp_bad:
        push ax
        mov byte [failed],1
        call stepno
        mov si,s_fail
        call outs
        pop ax
        push ax
        call hex4
        mov si,s_crlf
        call outs
        pop ax
        ret

stepno: mov ax,bx              ; BX = step number (decimal, < 100)
        mov bl,10
        div bl
        add ax,'00'
        mov [numbuf],ax
        mov byte [numbuf+2],0
        mov si,s_step
        call outs
        mov si,numbuf
        call outs
        ret

hex4:   mov cx,4               ; AX -> 4 hex digits into output
        mov di,numbuf
.h:     rol ax,4
        mov bl,al
        and bl,0Fh
        add bl,'0'
        cmp bl,'9'
        jbe .d
        add bl,7
.d:     mov [di],bl
        inc di
        loop .h
        mov byte [di],0
        mov si,numbuf
        call outs
        ret

outs:   push ax                ; DS:SI asciiz -> result file
        push bx
        push cx
        push dx
        mov dx,si
.l:     lodsb
        or al,al
        jnz .l
        mov cx,si
        sub cx,dx
        dec cx
        mov ah,40h
        mov bx,[hout]
        int 21h
        pop dx
        pop cx
        pop bx
        pop ax
        ret

usage   db 'usage: STEST H|C|N',13,10,'$'
fn_test db 'TEST.DAT',0
fn_other db 'OTHER.DAT',0
fn_count db 'COUNT.DAT',0
fn_ardy db 'A.RDY',0
fn_ago  db 'A.GO',0
fn_adon db 'A.DON',0
fn_bout db 'B.OUT',0
fn_bdon db 'B.DON',0
s_step  db 'step ',0
s_ok    db ' ok',13,10,0
s_fail  db ' FAIL ax=',0
s_crlf  db 13,10,0
failed  db 0
h1      dw 0
h2      dw 0
hout    dw 0
numbuf  times 6 db 0
buf     times 16 db 0
