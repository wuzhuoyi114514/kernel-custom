; Linux i386 entry point, built without libc or Antigravity's startup code.
; As init, replace this image with the native shell. As a shell command,
; exercise raw Linux write and exit numbers and return a nonzero status.
bits 32
global _start
section .text
_start:
    test esp, 15
    jnz .bad
    cmp dword [esp], 1
    jne .bad
    cmp dword [esp+4], 0
    je .bad
    cmp dword [esp+8], 0
    jne .bad
    mov eax, 4
    mov ebx, 1
    mov ecx, message
    mov edx, message_end - message
    int 0x80
    mov eax, 20
    int 0x80
    mov ebx, 42
    cmp eax, 1
    jne .exit
    mov eax, 11
    mov ebx, shell
    mov ecx, args
    xor edx, edx
    int 0x80
.bad:
    mov ebx, 99
.exit:
    mov eax, 1
    int 0x80

section .rodata
message: db 'Linux int80 OK', 10
message_end:
shell: db '/sh.elf', 0
align 4
args: dd shell, 0
