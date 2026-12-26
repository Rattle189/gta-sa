/* d3dx.S: Wine's free builds of d3dx9_43.dll and, when found beside it, d3dcompiler_43.dll and wined3d.dll (LGPL), with their notice, packed in when the build was given one
 * (see the Makefile). Nothing of the game and nothing of Microsoft's is in here. */
    .section .rodata.bundle, "a"
    .balign 16
    .globl bundle_d3dx
bundle_d3dx:
    .incbin D3DX_FILE
    .globl bundle_d3dx_end
bundle_d3dx_end:
#ifdef D3DC_FILE
    /* The HLSL compiler that goes with it, and the library its compiler code lies in. */
    .balign 16
    .globl bundle_d3dc
bundle_d3dc:
    .incbin D3DC_FILE
    .globl bundle_d3dc_end
bundle_d3dc_end:
    .balign 16
    .globl bundle_wined3d
bundle_wined3d:
    .incbin WINED3D_FILE
    .globl bundle_wined3d_end
bundle_wined3d_end:
#endif
    .balign 16
    .globl bundle_d3dx_notice
bundle_d3dx_notice:
    .incbin "build/d3dx-notice.txt"
    .byte 0
    .section .note.GNU-stack, "", @progbits
