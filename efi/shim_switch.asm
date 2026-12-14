BITS 64
default rel

global enter_kernel_compat
global enter_kernel_long

section .text

; EFI is already running in 64-bit long mode. Microsoft x64 arguments:
;   rcx = entry, rdx = Multiboot magic, r8 = Multiboot info, r9 = stack top
; The kernel entry uses the System V x86-64 ABI.
enter_kernel_long:
    cli
    cld
    mov rax, rcx
    mov rdi, rdx
    mov rsi, r8
    mov rsp, r9
    and rsp, -16
    sub rsp, 8                  ; SysV function entry: RSP % 16 == 8
    xor rbp, rbp
    jmp rax

; Copy this entire position-independent block to low EfiLoaderCode memory.
; Firmware may load BOOTX64.EFI above 4 GiB, while the compatibility-mode
; instruction pointer and the paging-disabled continuation must remain low.
; Microsoft x64 arguments: RCX=entry, RDX=magic, R8=info, R9=stack top.
global compat_trampoline_start
global compat_trampoline_end
align 16
enter_kernel_compat:
compat_trampoline_start:
    cli
    cld
    mov esi, ecx
    mov edi, edx
    mov ebx, r8d
    mov rsp, r9
    and rsp, -16
    lea rbp, [rel compat_trampoline_start]

    ; Build the GDTR on the stack so the copied code needs no writable data
    ; or absolute relocations, even on firmware that protects loader code.
    sub rsp, 16
    mov word [rsp], gdt_end - gdt - 1
    lea rax, [rel gdt]
    mov [rsp + 2], rax
    lgdt [rsp]
    add rsp, 16

    ; PCIDE must be cleared while paging is still enabled. Clearing CR0.PG
    ; with CR4.PCIDE set raises #GP on processors with PCID enabled by EFI.
    mov rax, cr4
    btr rax, 17
    mov cr4, rax

    mov ax, DATA_SEL
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov fs, ax
    mov gs, ax

    lea rax, [rel compatibility_mode_entry]
    push qword CODE_SEL
    push rax
    retfq

BITS 32
compatibility_mode_entry:
    mov eax, cr0
    and eax, 0x7FFFFFFF
    mov cr0, eax

    mov ecx, 0xC0000080
    rdmsr
    btr eax, 8
    wrmsr

    mov eax, cr4
    btr eax, 5               ; PAE
    btr eax, 12              ; LA57, if firmware used five-level paging
    mov cr4, eax

    lea eax, [ebp + protected_mode_entry - compat_trampoline_start]
    push dword CODE_SEL
    push eax
    retf

protected_mode_entry:
    mov ax, DATA_SEL
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    xor ebp, ebp
    mov eax, edi
    jmp esi

align 8
gdt:
    dq 0
    dq 0x00CF9B000000FFFF     ; accessed bits pre-set: GDT may be read-only
    dq 0x00CF93000000FFFF
gdt_end:
compat_trampoline_end:

CODE_SEL equ 0x08
DATA_SEL equ 0x10
