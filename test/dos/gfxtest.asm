; GFXTEST.COM - switches to graphics mode 13h, waits for a key (DOSBox4Doors test)
; nasm -f bin -o GFXTEST.COM gfxtest.asm
        org 100h
        mov ax,0013h
        int 10h
        xor ah,ah
        int 16h
        mov ax,0003h
        int 10h
        mov ax,4C00h
        int 21h
