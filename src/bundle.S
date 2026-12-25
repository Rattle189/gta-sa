/* bundle.S: the DXVK libraries and the licence notices, packed into the one-file build (make gta_sa).
 * Nothing of the game is in here. */
    .section .rodata.bundle, "a"
    .macro blob name, file
    .balign 16
    .globl \name
\name:
    .incbin "\file"
    .globl \name\()_end
\name\()_end:
    .endm
    blob bundle_dxvk_3_1_1, "third_party/dxvk-native-3.1.1/usr/lib/libdxvk_d3d9.so"
    blob bundle_dxvk_2_7_1, "third_party/dxvk-native-2.7.1/usr/lib/libdxvk_d3d9.so"
    blob bundle_dxvk_2_6_2, "third_party/dxvk-native-2.6.2/usr/lib/libdxvk_d3d9.so"
    blob bundle_notices, "build/notices.txt"
    .byte 0
    .section .note.GNU-stack, "", @progbits
