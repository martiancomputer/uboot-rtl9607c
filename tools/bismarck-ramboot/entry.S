/* SPDX-License-Identifier: GPL-2.0-or-later */
    .set noreorder
    .set nomips16
    .section .entry,"ax",@progbits
    .globl receiver_entry
    .ent receiver_entry
receiver_entry:
    move $t0, $sp
    lui $sp, 0xa102
    addiu $sp, $sp, -32
    sw $t0, 16($sp)
    sw $ra, 20($sp)
    sw $gp, 24($sp)
    lui $t1, %hi(result)
    sw $t0, %lo(result+20)($t1)
    sw $gp, %lo(result+24)($t1)
    jal receiver_main
     nop
    lw $t0, 16($sp)
    lw $ra, 20($sp)
    lw $gp, 24($sp)
    move $sp, $t0
    jr $ra
     nop
    .end receiver_entry
