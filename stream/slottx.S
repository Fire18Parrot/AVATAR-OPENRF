# SPDX-License-Identifier: GPL-2.0-only
# LOCAL copy of framelock8822c.S that also releases one queued TX packet per period: REG 0x522 (TX pause) is opened for
# 1.6 ms (longer than a packet; the host queues one per slot) every +70 fifths of a us, so packets leave on the chip's clock. *+60 enable, +64 next event5, +68 open, *+70 period5.
# LOCAL: frame-locked gapped LA capture for the 8822C/E embedded CPU (MIPS16). Derived from stream8822c.S.
# Labels: [M] measured on one adapter, [C] read from code, [G] a guess (explained in docs/RESEARCH.md of AVATAR-SBC-VRX).
# Times are fifths of a microsecond: the clock register counts whole ones, the VTX's frame (7163.08 us) needs a finer step.
#
# A capture = one pass over the 128 KiB ring (banks 0 and 1, 16384 samples at 20 MS/s, 819.2 us). Captures are
# armed on a schedule: arm5 += ival[parity] (fifths of a us, REG 0x568 x 5). Capture and shipping overlap:
#   bank 0 ships as soon as it is full, while the writer is in bank 1
#   the next capture may be armed once chunk 2 of bank 1 has gone: the writer needs 410 us to reach bank 1
# A slot that comes due before that is skipped (counted) and the schedule keeps its phase.
# Every wait loop calls `tick`, which arms and stops the LA on time.
# The host steers the phase with REG 0x1F0 (H2C box, unused here): [31:24] tag, [23:0] signed fifths of a us,
# added once to the schedule when the tag changes.
#
# State at 0x80208000 (* = host-seeded):
#  +00 magic  +04 seq (banks)  +08 running  +0c LA on  +10 next arm5  +14 stop5  *+18 capture length5
# *+1c bank 0 ready5 (after arm)  *+20 ival[0]  *+24 ival[1]  +28 parity offset  *+2c last correction word
#  +30 captures armed  +34 arm5 (latest)  +38 arming allowed  +3c slots skipped  +40 captures shipped
#  +44 arm5, +48 skipped/parity, +54 correction (being shipped)   +4c, +50 the same, latest capture
# Bank records at +100/+180 and the trailer as in stream8822c.S; trailer stamps: seq, arm5, start5, end5,
# correction word in force, skipped << 4 | parity offset (0: ival[0] follows this slot, 4: ival[1]).
        .set    noreorder
        .set    mips16

        .macro  LI32 reg, val
        lui     \reg, (((\val) + 0x8000) >> 16) & 0xffff
        addiu   \reg, ((\val) & 0xffff) - (((\val) & 0x8000) << 1)
        .endm

        .macro  NOW5                    # v0 = 5 * REG 0x568 (clobbers v1)
        lw      $3, 0x568($17)
        sll     $2, $3, 2
        addu    $2, $2, $3
        .endm

        .macro  SEND                    # C2H request in v0; returns when the engine has taken it
        sw      $2, 0x294($17)
99:     jal     tick
        nop
        lw      $2, 0x294($17)
        lui     $3, 1
        and     $2, $3
        bnez    $2, 99b
        .endm

        .macro  COPYW                   # a1 words from a0 to a2
98:     lw      $2, 0($4)
        sw      $2, 0($6)
        addiu   $4, 4
        addiu   $6, 4
        addiu   $5, -1
        bnez    $5, 98b
        .endm

        .text
        .globl  _start
_start:
        # 0x80208000 and 0xb864....: the CPU's data memory and the chip's registers as this CPU sees them [taken from the wifi-sdr project's programs].
        LI32    $16, 0x80208000         # s0 = state
        lui     $17, 0xb864             # s1 = MAC registers
        # "WSL1": tells the host that this program and not the maker's is running.
        LI32    $2, 0x57534c31
        sw      $2, 0($16)
        li      $2, 1
        sw      $2, 0x08($16)
        NOW5
        # 1 ms [G]: the host must be listening before the first capture is shipped.
        LI32    $3, 5000
        addu    $2, $2, $3
        sw      $2, 0x10($16)           # first capture 1 ms from now
        lw      $3, 0x6c($16)           # host: slot after the first capture, fifths of a us
        addu    $2, $2, $3
        sw      $2, 0x64($16)           # first TX slot 4 ms later
        li      $2, 1
        sw      $2, 0x38($16)

main:   jal     tick                    # wait for a new capture
        nop
        lw      $2, 0x30($16)
        lw      $3, 0x40($16)
        cmp     $2, $3
        bteqz   main
        sw      $2, 0x40($16)
        lw      $2, 0x34($16)
        sw      $2, 0x44($16)
        lw      $2, 0x4c($16)
        sw      $2, 0x48($16)
        lw      $2, 0x50($16)
        sw      $2, 0x54($16)
# `tick` in every wait loop: sending has no interrupt of its own, so a loop without it would make packets late.
1:      jal     tick                    # wait until bank 0 is full
        nop
        NOW5
        lw      $4, 0x44($16)
        subu    $2, $2, $4
        lw      $4, 0x1c($16)
        slt     $2, $4
        btnez   1b
        LI32    $7, 0x80208100          # a3 = bank 0 record
        b       ship

# Not before the writer has stopped: bank 1 is shipped whole, its last part must be there.
2:      jal     tick                    # bank 0 has gone: wait until the LA has stopped
        nop
        lw      $2, 0x0c($16)
        bnez    $2, 2b
        LI32    $7, 0x80208180

ship:   NOW5
        # The stamps first: they describe the capture that is being shipped, and the next one may begin while its last parts are still going out.
        LI32    $6, 0xb87010b0          # trailer stamps
        sw      $2, 8($6)               # start5
        lw      $2, 4($16)
        sw      $2, 0($6)               # seq
        lw      $2, 0x44($16)
        sw      $2, 4($6)               # arm5
        lw      $2, 0x54($16)
        sw      $2, 16($6)              # correction word in force when armed
        lw      $2, 0x48($16)
        sw      $2, 20($6)              # skipped << 4 | parity offset, when armed
        lw      $4, 0($7)
        LI32    $6, 0xb8701018
        li      $5, 32
        # The prefix would be overwritten by the header the first part needs in front of it, so it travels in the trailer.
        COPYW                           # prefix [0, 128)
        lw      $4, 4($7)
        li      $5, 6
        COPYW                           # [0x6000, 0x6018)

        move    $4, $7
        addiu   $4, 8                   # a0 = &record.chunk[0]
        li      $5, 5
4:      LI32    $2, 0x80208100
        cmp     $7, $2
        bteqz   3f                      # bank 0: arming stays off
        li      $2, 2
        cmp     $5, $2
        btnez   3f
        li      $2, 1
        # Only now: see the top, the writer needs 410 us to come round to what is still being shipped.
        sw      $2, 0x38($16)           # bank 1, chunks 0..2 gone: the next capture may start
3:      lw      $6, 0($4)
        lw      $2, 8($4)
        sw      $2, 0($6)               # length | OWN
        li      $2, 0
        sw      $2, 4($6)
        sw      $2, 12($6)
        sw      $2, 16($6)
        sw      $2, 20($6)
        lui     $2, 0x1000
        sw      $2, 8($6)               # C2H
        lw      $2, 4($4)
        SEND
        addiu   $4, 12
        addiu   $5, -1
        bnez    $5, 4b

        NOW5
        LI32    $6, 0xb87010b0
        sw      $2, 12($6)              # end5
        LI32    $2, 0x00011000
        SEND                            # trailer
        lw      $2, 4($16)
        addiu   $2, 1
        sw      $2, 4($16)
        LI32    $2, 0x80208100
        cmp     $7, $2
        bteqz   2b
        b       main

# Arms / stops the LA when due. Clobbers v0, v1, T.
        .align  2
# $4 and $5 are saved to memory on every call. Slower than spare registers, but see the remark.
tick:   sw      $4, 0x58($16)           # (parking these in $8/$9 crashed the CPU)
        sw      $5, 0x5c($16)
        NOW5
        lw      $4, 0x60($16)
        # +60 is 0 for a program that only listens: then the sending queue is never touched.
        beqz    $4, 13f
        lw      $5, 0x64($16)
        subu    $5, $2, $5
        # Difference and sign instead of a comparison: the clock is 32 bits long and runs over.
        slti    $5, 0
        btnez   13f
        lw      $4, 0x68($16)
        bnez    $4, 11f
        li      $4, 0                   # open
        sb      $4, 0x522($17)
        li      $4, 1
        sw      $4, 0x68($16)
        # 1.6 ms: a packet is 4 ms long, but it only has to begin while the gate is open [M: one packet leaves in each slot].
        li      $5, 8000                # open 1.6 ms: one packet per slot
        b       12f
# [M] the 0xff in the remark: later the sender also got stuck with 0x10, when the receive gain was very low. So which of the two did it is open.
11:     li      $4, 0x10                # close (management queue only: 0xff wedged the sender now and then)
        sb      $4, 0x522($17)
        li      $4, 0
        sw      $4, 0x68($16)
        lw      $5, 0x70($16)
        addiu   $5, -8000
12:     lw      $4, 0x64($16)
        addu    $4, $4, $5
        sw      $4, 0x64($16)
13:     lw      $4, 0x0c($16)
        beqz    $4, 5f
        lw      $5, 0x14($16)           # running
        subu    $5, $2, $5
        slti    $5, 0
        btnez   9f
        li      $3, 0
        # 0x7c0: control of the capture unit; 0 stops it, 0xcb starts it [taken from the wifi-sdr project].
        sb      $3, 0x7c0($17)
        sw      $3, 0x0c($16)
        b       9f
5:      lw      $5, 0x10($16)           # idle
        subu    $5, $2, $5
        slti    $5, 0
        btnez   9f
        # Arming refused: counted as skipped, and the schedule goes on in step. Capturing late would put every later capture in the wrong place.
        lw      $4, 0x38($16)
        beqz    $4, 6f
        li      $3, 0xcb
        sb      $3, 0x7c0($17)          # arm: the writer starts at bank 0
        NOW5
        sw      $2, 0x34($16)
        lw      $4, 0x18($16)
        addu    $2, $2, $4
        sw      $2, 0x14($16)
        li      $2, 0
        sw      $2, 0x38($16)
        li      $2, 1
        sw      $2, 0x0c($16)
        lw      $2, 0x30($16)
        addiu   $2, 1
        sw      $2, 0x30($16)
        lw      $2, 0x2c($16)
        sw      $2, 0x50($16)
        lw      $2, 0x3c($16)
        sll     $2, $2, 4
        lw      $3, 0x28($16)
        addu    $2, $2, $3
        sw      $2, 0x4c($16)
        b       7f
6:      lw      $2, 0x3c($16)
        addiu   $2, 1
        sw      $2, 0x3c($16)
7:      lw      $4, 0x28($16)           # schedule the next slot
        addu    $5, $4, $16
        # The list ends with a 0, so patterns of one to four captures need no length.
        lw      $5, 0x200($5)           # LOCAL: up to 4 intervals at +200, ended by a 0
        addiu   $4, 4
        addu    $2, $4, $16
        lw      $2, 0x200($2)
        bnez    $2, 71f
        li      $4, 0
71:     sw      $4, 0x28($16)
        lw      $4, 0x10($16)
        addu    $4, $4, $5
        lw      $3, 0x1f0($17)
        lw      $5, 0x2c($16)
        # Compared as a whole word: the tag in the top byte makes two equal corrections in a row count twice.
        cmp     $3, $5
        bteqz   8f
        sw      $3, 0x2c($16)
        # Sign of the 24-bit number.
        sll     $3, $3, 8
        sra     $3, $3, 8
        addu    $4, $4, $3
        lw      $5, 0x64($16)           # the sending slot moves with the captures
        addu    $5, $5, $3
        sw      $5, 0x64($16)
8:      sw      $4, 0x10($16)
9:      lw      $4, 0x58($16)
        lw      $5, 0x5c($16)
        jr      $31
        nop
