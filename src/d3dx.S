/* d3dx.S: Wine's free build of d3dx9_43.dll (LGPL) and its notice, packed in when the build was given one
 * (see the Makefile). Nothing of the game and nothing of Microsoft's is in here. */
    .section .rodata.bundle, "a"
    .balign 16
    .globl bundle_d3dx
bundle_d3dx:
    .incbin D3DX_FILE
    .globl bundle_d3dx_end
bundle_d3dx_end:
    .balign 16
    .globl bundle_d3dx_notice
bundle_d3dx_notice:
    .incbin "build/d3dx-notice.txt"
    .byte 0
    .section .note.GNU-stack, "", @progbits
