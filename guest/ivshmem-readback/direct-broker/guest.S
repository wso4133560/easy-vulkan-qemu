.section .text
.code32
.align 4
.long 0x1badb002,0,-0x1badb002
.global _start
_start:
    movw $0xcf8,%dx
    movl $0x80002818,%eax
    outl %eax,%dx
    movw $0xcfc,%dx
    movl $0x30000000,%eax
    outl %eax,%dx
    movw $0xcf8,%dx
    movl $0x8000281c,%eax
    outl %eax,%dx
    movw $0xcfc,%dx
    xorl %eax,%eax
    outl %eax,%dx
    movw $0xcf8,%dx
    movl $0x80002804,%eax
    outl %eax,%dx
    movw $0xcfc,%dx
    inl %dx,%eax
    orl $2,%eax
    outl %eax,%dx
    movl $0x30000000,%esi
    cmpl $0x44515645,(%esi)
    jne fail
    cmpl $0x3142414d,4(%esi)
    jne fail
    movl $0x771bcafe,0x400000(%esi)
    movw $0xe9,%dx
    movl $pass,%esi
    jmp print
fail:
    movw $0xe9,%dx
    movl $failed,%esi
print:
    lodsb
    testb %al,%al
    jz afterprint
    outb %al,%dx
    jmp print
afterprint:
    movl $0x30000000,%esi
await_gpu:
    pause
    cmpl $0x771bcafe,0x400004(%esi)
    jne await_gpu
    movl $0xe7a44b2d,0x400008(%esi)
pause:
    cli
    hlt
    jmp pause
pass: .asciz "guest read exporter header and wrote 0x771bcafe at BAR2+4MiB\n"
failed: .asciz "guest header mismatch\n"
