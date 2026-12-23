; DOORTEST.COM - test door for DOSBox4Doors (written for this project)
;
;   DOORTEST /M   multi-node FOSSIL door: reads C:\BBS\DOOR.SYS, checks carrier
;   DOORTEST /S   single-node FOSSIL door: reads DOORFILE.SR from the current
;                 directory (copydrop), reports and creates INUSE.FLG, and
;                 ignores carrier (a door that never notices a hangup)
;   DOORTEST /U   drives the UART at 3F8h directly (no FOSSIL calls)
;
; Protocol for the test harness:
;   "DOOR <mode> node=<n> user=<name> ...\r\n"
;   "Your SysOp is: Bob\r\n"              (for text replacement tests)
;   "READY> "
;   then echoes every byte upper-cased until it gets Q: "\r\nBYE\r\n", exit 0
; nasm -f bin -o DOORTEST.COM doortest.asm
        org 100h

start:
        ; mode letter after '/'
        mov si,81h
.scan:  lodsb
        cmp al,0Dh
        je .gotmode
        cmp al,'/'
        jne .scan
        lodsb
        and al,0DFh
        mov [mode],al
.gotmode:
        cmp byte [mode],'U'
        je .uinit
        ; FOSSIL init, port 0 (COM1)
        mov ah,04h
        xor dx,dx
        xor bx,bx
        int 14h
        cmp ax,1954h
        je .finit_ok
        mov dx,msg_nofossil
        mov ah,09h
        int 21h
        mov ax,4C03h
        int 21h
.finit_ok:
        jmp .read
.uinit:
        mov dx,3FBh             ; LCR: 8N1, DLAB off
        mov al,03h
        out dx,al
        mov dx,3F9h             ; IER: no interrupts
        xor al,al
        out dx,al
        mov dx,3FCh             ; MCR: DTR RTS OUT2
        mov al,0Bh
        out dx,al

.read:
        cmp byte [mode],'S'
        je .read_sr
        ; DOOR.SYS: line 4 = node, line 10 = user
        mov dx,fn_doorsys
        call readfile
        jc .nofile
        mov cx,4
        call getline
        mov [node_p],si
        mov cx,10
        call getline
        mov [user_p],si
        jmp .hello
.read_sr:
        mov dx,fn_doorfile
        call readfile
        jc .nofile
        mov cx,1
        call getline
        mov [user_p],si
        mov word [node_p],one_str
        ; stale lock?
        mov dx,fn_inuse
        mov ax,3D00h
        int 21h
        jc .clean
        mov bx,ax
        mov ah,3Eh
        int 21h
        mov word [lock_p],str_stale
        jmp .mklock
.clean: mov word [lock_p],str_clean
.mklock:
        mov dx,fn_inuse
        mov ah,3Ch
        xor cx,cx
        int 21h
        jc .hello
        mov bx,ax
        mov ah,3Eh
        int 21h
        jmp .hello
.nofile:
        mov si,msg_nodrop
        call out_str
        jmp .bye

.hello:
        mov si,msg_door
        call out_str
        mov al,[mode]
        call out_char
        mov si,msg_node
        call out_str
        mov si,[node_p]
        call out_str
        mov si,msg_user
        call out_str
        mov si,[user_p]
        call out_str
        cmp byte [mode],'S'
        jne .nolock
        mov si,msg_lock
        call out_str
        mov si,[lock_p]
        call out_str
.nolock:
        mov si,msg_crlf
        call out_str
        mov si,msg_sysop
        call out_str
        mov si,msg_ready
        call out_str

.loop:
        call in_char            ; AL = byte, CF = hangup
        jc .lost
        cmp al,'Q'
        je .bye
        cmp al,'q'
        je .bye
        cmp al,'a'
        jb .echo
        cmp al,'z'
        ja .echo
        sub al,20h
.echo:  call out_char
        jmp .loop

.lost:  ; carrier lost (mode M): leave at once, like a well-behaved door
        mov ah,05h
        xor dx,dx
        int 14h
        mov ax,4C02h
        int 21h

.bye:
        mov si,msg_bye
        call out_str
        cmp byte [mode],'S'
        jne .nodel
        mov dx,fn_inuse
        mov ah,41h
        int 21h
.nodel:
        cmp byte [mode],'U'
        je .ubye
        mov ah,08h              ; flush output
        xor dx,dx
        int 14h
        mov ah,05h
        xor dx,dx
        int 14h
        jmp .exit
.ubye:  ; wait until the transmitter is empty
        mov dx,3FDh
.uw:    in al,dx
        test al,40h
        jz .uw
.exit:  mov ax,4C00h
        int 21h

; ---- read a file (DX = name) into buf, zero-terminated. CF on error.
readfile:
        mov ax,3D00h
        int 21h
        jc .r
        mov bx,ax
        mov ah,3Fh
        mov cx,4000
        mov dx,buf
        int 21h
        pushf
        mov di,buf
        add di,ax
        mov byte [di],0
        mov ah,3Eh
        int 21h
        popf
.r:     ret

; ---- SI = start of line CX (1-based) in buf, terminated with 0 (in place)
getline:
        mov si,buf
.next:  dec cx
        jz .found
.skip:  lodsb
        or al,al
        jz .eof
        cmp al,0Ah
        jne .skip
        jmp .next
.eof:   dec si
        ret
.found: ; terminate this line in a copy so later lines stay intact
        mov di,si
.t:     mov al,[di]
        or al,al
        jz .done
        cmp al,0Dh
        je .cut
        cmp al,0Ah
        je .cut
        inc di
        jmp .t
.cut:   ; copy the line into the line pool
        push si
        mov cx,di
        sub cx,si
        mov di,[pool]
        mov bx,di
        rep movsb
        mov byte [di],0
        inc di
        mov [pool],di
        pop si
        mov si,bx
.done:  ret

; ---- output
out_str:
        lodsb
        or al,al
        jz .e
        call out_char
        jmp out_str
.e:     ret

out_char:
        cmp byte [mode],'U'
        je .u
        push ax
        mov ah,01h
        xor dx,dx
        int 14h
        pop ax
        ret
.u:     push ax
        mov dx,3FDh
.w:     in al,dx
        test al,20h
        jz .w
        pop ax
        mov dx,3F8h
        out dx,al
        ret

; ---- input: AL = byte; CF set when carrier is lost (mode M only)
in_char:
        cmp byte [mode],'U'
        je .u
.poll:  mov ah,03h
        xor dx,dx
        int 14h
        test ah,01h             ; data ready
        jnz .get
        cmp byte [mode],'M'
        jne .idle
        test al,80h             ; DCD
        jz .gone
.idle:  int 28h                 ; give time away
        jmp .poll
.get:   mov ah,02h
        xor dx,dx
        int 14h
        clc
        ret
.gone:  stc
        ret
.u:     mov dx,3FDh
.uw:    in al,dx
        test al,01h
        jnz .ug
        int 28h
        jmp .uw
.ug:    mov dx,3F8h
        in al,dx
        clc
        ret

mode        db 'M'
fn_doorsys  db 'C:\BBS\DOOR.SYS',0
fn_doorfile db 'DOORFILE.SR',0
fn_inuse    db 'INUSE.FLG',0
one_str     db '1',0
str_stale   db 'STALE',0
str_clean   db 'CLEAN',0
msg_nofossil db 'DOORTEST: no FOSSIL',13,10,'$'
msg_nodrop  db 'DOORTEST: drop file not found',13,10,0
msg_door    db 'DOOR ',0
msg_node    db ' node=',0
msg_user    db ' user=',0
msg_lock    db ' lock=',0
msg_crlf    db 13,10,0
msg_sysop   db 'Your SysOp is: Bob',13,10,0
msg_ready   db 'READY> ',0
msg_bye     db 13,10,'BYE',13,10,0
node_p      dw one_str
user_p      dw one_str
lock_p      dw str_clean
pool        dw linepool
endprog:
linepool    equ endprog
buf         equ endprog+256
