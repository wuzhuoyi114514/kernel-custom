global outb
outb:
    mov dx, [esp+4]
    mov al, [esp+8]
    out dx, al
    ret

global inb
inb:
    mov dx, [esp+4]
    in al, dx
    ret

global insw
insw:
    push edi           ; 保存 edi (cdecl callee-saved)
    mov dx, [esp+8]    ; 端口
    mov edi, [esp+12]  ; 缓冲区
    mov ecx, [esp+16]  ; 总字数
    rep insw           ; 将端口数据循环存入 edi 指向的内存
    pop edi            ; 恢复 edi
    ret

global outsw
outsw:
    push esi           ; 保存 esi (cdecl callee-saved)
    mov dx, [esp+8]    ; 端口
    mov esi, [esp+12]  ; 缓冲区
    mov ecx, [esp+16]  ; 总字数
    rep outsw          ; 将 esi 指向的内存循环写出到端口
    pop esi            ; 恢复 esi
    ret

global inw
inw:
    mov dx, [esp+4]
    in ax, dx
    ret

global outw
outw:
    mov dx, [esp+4]
    mov ax, [esp+8]
    out dx, ax
    ret

global inl
inl:
    mov dx, [esp+4]
    in eax, dx
    ret

global outl
outl:
    mov dx, [esp+4]
    mov eax, [esp+8]
    out dx, eax
    ret

