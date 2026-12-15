bits 64
default rel
section .text
global load_tables, idle, vectors
extern dispatch
load_tables:
    lgdt [rdi]
    push qword 8
    lea rax,[rel .cs]
    push rax
    retfq
.cs:
    mov ax,16
    mov ss,ax
    mov ds,ax
    mov es,ax
    xor eax,eax
    mov fs,ax
    mov gs,ax
    mov ax,40
    ltr ax
    lidt [rsi]
    ret

%assign i 0
%rep 256
isr%+i:
%if i != 8 && i != 10 && i != 11 && i != 12 && i != 13 && i != 14 && i != 17 && i != 21 && i != 29 && i != 30
    push qword 0
%endif
    push qword i
    jmp trap_entry
%assign i i+1
%endrep

; SYSCALL leaves RSP untouched. The two words at KERNEL_GS_BASE are
; the TSS stack top and a scratch slot private to this CPU. IF is masked.
global linux_entry
linux_entry:
    swapgs
    mov [gs:8],rsp
    mov rsp,[gs:0]
    push qword 0x1b
    push qword [gs:8]
    swapgs
    push r11
    push qword 0x23
    push rcx
    push qword 0
    push qword 256
trap_entry:
    cld
    push rax
    push rbx
    push rcx
    push rdx
    push rbp
    push rsi
    push rdi
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15
    mov rdi,rsp
    mov rsi,cr2
    call dispatch
    test eax,eax
    jz .empty
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdi
    pop rsi
    pop rbp
    pop rdx
    pop rcx
    pop rbx
    pop rax
    add rsp,16
    iretq
.empty:
    lea rdi,[rsp+176]
idle:
    mov rsp,rdi
.loop:
    sti
    hlt
    jmp .loop

section .rodata
align 8
vectors:
%assign i 0
%rep 256
    dq isr%+i
%assign i i+1
%endrep

; Copied into the page reserved by EFI. SIPI enters at CS:0. All references
; before the far jump are relative to this segment. APs boot one at a time.
global ap_begin, ap_end, ap_args
align 16
bits 16
ap_begin:
    cli
    cld
    mov ax,cs
    mov ds,ax
    movzx ebx,ax
    shl ebx,4
    lea eax,[ebx+ap_gdt-ap_begin]
    mov [ap_gdtr-ap_begin+2],eax
    lea eax,[ebx+ap_long-ap_begin]
    mov [ap_target-ap_begin],eax
    lgdt [ap_gdtr-ap_begin]
    mov eax,0x620
    mov cr4,eax
    mov eax,[ap_args-ap_begin]
    mov cr3,eax
    mov ecx,0xc0000080
    rdmsr
    or eax,0x900
    wrmsr
    mov eax,0x80010033
    mov cr0,eax
    jmp dword far [ap_target-ap_begin]
ap_target: dd 0
    dw 8
ap_gdtr: dw 23
    dd 0
align 8
ap_gdt: dq 0,0x00af9b000000ffff,0x00cf93000000ffff
bits 64
ap_long:
    mov ax,16
    mov ds,ax
    mov es,ax
    mov ss,ax
    mov rsp,[rel ap_args+8]
    mov rdi,[rel ap_args+16]
    call [rel ap_args+24]
    ud2
align 8
ap_args: times 4 dq 0
ap_end:
section .note.GNU-stack noalloc noexec nowrite progbits
