; CONTEST.COM - full-screen console test program for DOSBox4Doors
; (written for this project; no comm support at all)
;
; Draws a box straight into video memory, a line "Your SysOp is: Bob" for
; screen-replacement tests, and shows each key pressed as "KEY=x".
; Q quits (errorlevel 0). nasm -f bin -o CONTEST.COM contest.asm
        org 100h

start:
        mov ax,0003h            ; 80x25 colour text, clears the screen
        int 10h
        mov ax,0B800h
        mov es,ax
        ; frame: rows 0-8, cols 0-59, double line, yellow on blue
        mov ah,1Eh
        xor di,di
        mov al,0C9h
        stosw
        mov cx,58
        mov al,0CDh
        rep stosw
        mov al,0BBh
        stosw
        mov bx,1
.side:  mov ax,bx
        mov dx,160
        mul dx
        mov di,ax
        mov ax,1EBAh
        stosw
        mov cx,58
        mov ax,1E20h
        rep stosw
        mov ax,1EBAh
        stosw
        inc bx
        cmp bx,8
        jb .side
        mov di,8*160
        mov ax,1EC8h
        stosw
        mov cx,58
        mov al,0CDh
        rep stosw
        mov al,0BCh
        stosw
        ; texts
        mov di,1*160+4
        mov si,t_title
        mov ah,1Fh
        call puts
        mov di,3*160+4
        mov si,t_sysop
        mov ah,1Eh
        call puts
        mov di,5*160+4
        mov si,t_help
        mov ah,1Eh
        call puts
        ; cursor below the box
        mov ah,02h
        xor bh,bh
        mov dx,0A00h
        int 10h
.key:   xor ah,ah
        int 16h
        cmp al,'q'
        je .quit
        cmp al,'Q'
        je .quit
        mov [t_key+4],al
        mov di,7*160+4
        mov si,t_key
        mov ah,1Ah
        call puts
        jmp .key
.quit:  mov ax,0003h
        int 10h
        mov dx,t_bye
        mov ah,09h
        int 21h
        mov ax,4C00h
        int 21h

puts:   lodsb
        or al,al
        jz .e
        stosw
        jmp puts
.e:     ret

t_title db 'CONSOLE TEST ',0B3h,' box drawing ',0C4h,0C5h,0C4h,0
t_sysop db 'Your SysOp is: Bob',0
t_help  db 'Press keys, Q quits',0
t_key   db 'KEY=?',0
t_bye   db 'CONTEST BYE',13,10,'$'
