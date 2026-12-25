/* Mode-switch thunks between 64-bit host code and the 32-bit guest image.
 *
 * The blob between thunk_blob_start and thunk_blob_end is copied to a page
 * below 4 GiB so that 32-bit code can reach it with a far jump to the 64-bit
 * code segment (selector 0x33). Guest code runs in the 32-bit compatibility
 * segment (selector 0x23) with FS loaded from an LDT entry that points at the
 * thread's TEB. The host FS base (glibc TLS) is kept at TEB+0x1000 and is
 * restored on every entry into 64-bit code.
 */
#define TEB_HOSTFS   0x1000
#define ARCH_SET_FS  0x1002
#define SYS_arch_prctl 158

    .text
    .balign 16
    .globl thunk_blob_start, thunk_blob_end, thunk_disp, thunk_in64, thunk_ret64
thunk_blob_start:
thunk_disp:
    .quad 0                         /* address of import_dispatch() */

/* Entered from an import stub. Stack: [idx][return address][args...] */
thunk_in64:
    mov   %esp, %esp
    push  %rsi
    push  %rdi
    push  %r12
    push  %rbp
    mov   %fs, %r12d
    mov   %fs:TEB_HOSTFS, %rsi
    mov   $ARCH_SET_FS, %edi
    mov   $SYS_arch_prctl, %eax
    syscall
    mov   %rsp, %rbp
    mov   32(%rbp), %edi            /* import index */
    lea   40(%rbp), %rsi            /* guest argument array */
    sub   $16, %rsp
    and   $-16, %rsp
    movl  $0, 4(%rsp)
    mov   %rsp, %rdx                /* out: { u32 pop bytes; u32 has_fp_result; double fp_result } */
    call  *thunk_disp(%rip)
    mov   (%rsp), %ecx
    cmpl  $0, 4(%rsp)
    je    1f
    fldl  8(%rsp)                   /* floating-point results go back in st(0) */
1:
    mov   %rbp, %rsp
    mov   %r12d, %fs
    mov   %rax, %rdx
    shr   $32, %rdx                 /* edx:eax for 64-bit results */
    mov   %eax, %eax
    pop   %rbp
    pop   %r12
    pop   %rdi
    pop   %rsi
    mov   4(%rsp), %r8d             /* guest return address */
    lea   8(%rsp,%rcx), %rsp
    sub   $8, %rsp
    mov   %r8d, (%rsp)
    movl  $0x23, 4(%rsp)
    lret

/* Entered when a guest function called through call32() returns. */
thunk_ret64:
    mov   %ebp, %esp
    mov   %eax, %ebx
    mov   %edx, %r12d
    mov   %fs:TEB_HOSTFS, %rsi
    mov   $ARCH_SET_FS, %edi
    mov   $SYS_arch_prctl, %eax
    syscall
    mov   %r12, %rax
    shl   $32, %rax
    or    %rbx, %rax
    pop   %r15
    pop   %r14
    pop   %r13
    pop   %r12
    pop   %rbp
    pop   %rbx
    ret
thunk_blob_end:

/* uint64_t call32(uint32_t fn, const uint32_t *args, int nargs,
 *                 uint32_t fs_selector, uint32_t ret_stub);
 * Must be called with the stack pointer below 4 GiB. */
    .globl call32
call32:
    push  %rbx
    push  %rbp
    push  %r12
    push  %r13
    push  %r14
    push  %r15
    mov   %rsp, %rbp
    mov   %edx, %eax
    shl   $2, %rax
    sub   %rax, %rsp
    and   $-16, %rsp
    xor   %r9d, %r9d
1:  cmp   %edx, %r9d
    jge   2f
    mov   (%rsi,%r9,4), %eax
    mov   %eax, (%rsp,%r9,4)
    inc   %r9d
    jmp   1b
2:  sub   $12, %rsp
    mov   %edi, (%rsp)
    movl  $0x23, 4(%rsp)
    mov   %r8d, 8(%rsp)
    mov   $0x2b, %eax
    mov   %eax, %ds
    mov   %eax, %es
    mov   %ecx, %fs
    xor   %eax, %eax
    xor   %ebx, %ebx
    xor   %ecx, %ecx
    xor   %edx, %edx
    xor   %esi, %esi
    xor   %edi, %edi
    lret

/* void run_on_stack(void *stack_top, void (*fn)(void)); */
    .globl run_on_stack
run_on_stack:
    push  %rbx
    mov   %rsp, %rbx
    mov   %rdi, %rsp
    call  *%rsi
    mov   %rbx, %rsp
    pop   %rbx
    ret
    .section .note.GNU-stack,"",@progbits
