/* Default exception handler: copies the registers of the faulting thread to
 * user memory and lets that thread continue in the game's own handler. */
    .set noreorder
    .set noat
    .text
    .globl crash_entry
    .ent crash_entry
crash_entry:
    nop
    nop
    lui   $v0, %hi(crash_regs)
    lw    $v0, %lo(crash_regs)($v0)
    sw    $zero, 0($v0)
    sw    $at, 4($v0)
    cfc0  $at, $4
    sw    $at, 8($v0)
    cfc0  $at, $5
    sw    $at, 12($v0)
    sw    $4, 16($v0)
    sw    $5, 20($v0)
    sw    $6, 24($v0)
    sw    $7, 28($v0)
    sw    $8, 32($v0)
    sw    $9, 36($v0)
    sw    $10, 40($v0)
    sw    $11, 44($v0)
    sw    $12, 48($v0)
    sw    $13, 52($v0)
    sw    $14, 56($v0)
    sw    $15, 60($v0)
    sw    $16, 64($v0)
    sw    $17, 68($v0)
    sw    $18, 72($v0)
    sw    $19, 76($v0)
    sw    $20, 80($v0)
    sw    $21, 84($v0)
    sw    $22, 88($v0)
    sw    $23, 92($v0)
    sw    $24, 96($v0)
    sw    $25, 100($v0)
    sw    $26, 104($v0)
    sw    $27, 108($v0)
    sw    $28, 112($v0)
    sw    $29, 116($v0)
    sw    $30, 120($v0)
    sw    $31, 124($v0)
    mfc0  $v1, $12
    sw    $v1, 128($v0)
    mflo  $a1
    sw    $a1, 132($v0)
    mfhi  $a1
    sw    $a1, 136($v0)
    mfc0  $a1, $8
    sw    $a1, 140($v0)
    mfc0  $a1, $13
    sw    $a1, 144($v0)
    mfc0  $a1, $14
    sw    $a1, 148($v0)
    lui   $a0, 0x2000
    and   $a0, $a0, $v1
    beqz  $a0, 1f
    sw    $zero, 152($v0)
    cfc1  $a1, $31
    sw    $a1, 152($v0)
    ctc1  $zero, $31
1:
    move  $a0, $v0
    lui   $v1, %hi(crash_user)
    lw    $v1, %lo(crash_user)($v1)
    mtc0  $v1, $14
    nop
    nop
    nop
    eret
    nop
    nop
    .end crash_entry
