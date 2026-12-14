#ifndef UNAI_RV32_BASE_ASM
#define UNAI_RV32_BASE_ASM
.macro sh1add d,a,b
.ifnc \d,\b
slli \d, \a, 1
add \d, \d, \b
.exitm
.endif
.ifnc \d,t6
.ifnc \a,t6
.ifnc \b,t6
addi sp, sp, -16
sw t6, 0(sp)
slli t6, \a, 1
add \d, t6, \b
lw t6, 0(sp)
addi sp, sp, 16
.exitm
.endif
.endif
.endif
.ifnc \d,t5
.ifnc \a,t5
.ifnc \b,t5
addi sp, sp, -16
sw t5, 0(sp)
slli t5, \a, 1
add \d, t5, \b
lw t5, 0(sp)
addi sp, sp, 16
.exitm
.endif
.endif
.endif
.ifnc \d,t4
.ifnc \a,t4
.ifnc \b,t4
addi sp, sp, -16
sw t4, 0(sp)
slli t4, \a, 1
add \d, t4, \b
lw t4, 0(sp)
addi sp, sp, 16
.exitm
.endif
.endif
.endif
.ifnc \d,t3
.ifnc \a,t3
.ifnc \b,t3
addi sp, sp, -16
sw t3, 0(sp)
slli t3, \a, 1
add \d, t3, \b
lw t3, 0(sp)
addi sp, sp, 16
.exitm
.endif
.endif
.endif
.error "No temporary register"
.endm
.macro sh2add d,a,b
.ifnc \d,\b
slli \d, \a, 2
add \d, \d, \b
.exitm
.endif
.ifnc \d,t6
.ifnc \a,t6
.ifnc \b,t6
addi sp, sp, -16
sw t6, 0(sp)
slli t6, \a, 2
add \d, t6, \b
lw t6, 0(sp)
addi sp, sp, 16
.exitm
.endif
.endif
.endif
.ifnc \d,t5
.ifnc \a,t5
.ifnc \b,t5
addi sp, sp, -16
sw t5, 0(sp)
slli t5, \a, 2
add \d, t5, \b
lw t5, 0(sp)
addi sp, sp, 16
.exitm
.endif
.endif
.endif
.ifnc \d,t4
.ifnc \a,t4
.ifnc \b,t4
addi sp, sp, -16
sw t4, 0(sp)
slli t4, \a, 2
add \d, t4, \b
lw t4, 0(sp)
addi sp, sp, 16
.exitm
.endif
.endif
.endif
.ifnc \d,t3
.ifnc \a,t3
.ifnc \b,t3
addi sp, sp, -16
sw t3, 0(sp)
slli t3, \a, 2
add \d, t3, \b
lw t3, 0(sp)
addi sp, sp, 16
.exitm
.endif
.endif
.endif
.error "No temporary register"
.endm
.macro ror d,a,b
.ifnc \d,t6
.ifnc \a,t6
.ifnc \b,t6
addi sp, sp, -16
sw t6, 0(sp)
neg t6, \b
sll t6, \a, t6
srl \d, \a, \b
or \d, \d, t6
lw t6, 0(sp)
addi sp, sp, 16
.exitm
.endif
.endif
.endif
.ifnc \d,t5
.ifnc \a,t5
.ifnc \b,t5
addi sp, sp, -16
sw t5, 0(sp)
neg t5, \b
sll t5, \a, t5
srl \d, \a, \b
or \d, \d, t5
lw t5, 0(sp)
addi sp, sp, 16
.exitm
.endif
.endif
.endif
.ifnc \d,t4
.ifnc \a,t4
.ifnc \b,t4
addi sp, sp, -16
sw t4, 0(sp)
neg t4, \b
sll t4, \a, t4
srl \d, \a, \b
or \d, \d, t4
lw t4, 0(sp)
addi sp, sp, 16
.exitm
.endif
.endif
.endif
.ifnc \d,t3
.ifnc \a,t3
.ifnc \b,t3
addi sp, sp, -16
sw t3, 0(sp)
neg t3, \b
sll t3, \a, t3
srl \d, \a, \b
or \d, \d, t3
lw t3, 0(sp)
addi sp, sp, 16
.exitm
.endif
.endif
.endif
.error "No temporary register"
.endm
.macro min d,a,b
blt \a, \b, .Lchoose_a\@
mv \d, \b
j .Lselect_done\@
.Lchoose_a\@: mv \d, \a
.Lselect_done\@:
.endm
.macro max d,a,b
bge \a, \b, .Lchoose_a\@
mv \d, \b
j .Lselect_done\@
.Lchoose_a\@: mv \d, \a
.Lselect_done\@:
.endm
.macro minu d,a,b
bltu \a, \b, .Lchoose_a\@
mv \d, \b
j .Lselect_done\@
.Lchoose_a\@: mv \d, \a
.Lselect_done\@:
.endm
.macro maxu d,a,b
bgeu \a, \b, .Lchoose_a\@
mv \d, \b
j .Lselect_done\@
.Lchoose_a\@: mv \d, \a
.Lselect_done\@:
.endm
.macro sext.b d,a
slli \d, \a, 24
srai \d, \d, 24
.endm
.macro sext.h d,a
slli \d, \a, 16
srai \d, \d, 16
.endm
.macro zext.h d,a
slli \d, \a, 16
srli \d, \d, 16
.endm
.macro rori d,a,n
addi sp, sp, -16
sw t6, 0(sp)
slli t6, \a, (32 - \n)
srli \d, \a, \n
or \d, \d, t6
lw t6, 0(sp)
addi sp, sp, 16
.endm
#endif
