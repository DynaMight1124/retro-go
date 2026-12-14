/* Retro-Go private JIT frame. No task stack or interrupt storage here.
 * Match RV32REC_LOW, RV32REC_SLOTS and RV32REC_KNOWN_BOARD. */
.section .bss.rv32rec_frame,"aw",@nobits
.balign 16
.global rv32rec_frame, psxRegs, rv32rec_gte_known, rv32rec_gte_unr
rv32rec_frame:
    .skip 512 + 64
psxRegs:
    .skip 880
rv32rec_gte_known:
    .skip 4
rv32rec_gte_unr:
    .skip 4
