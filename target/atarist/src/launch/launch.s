; md-console's launch image: the cartridge the ST boots a game from.
; (C) 2023-2026 by Diego Parrilla
; License: GPL v3
;
; After a launch the RP serves this image instead of the menu's. It is the
; Drives Emulator's floppy (floppy.s and inc/, copied from
; md-drives-emulator v1.2.2, the build the collection's verdicts were made
; with) behind this header, which replaces its main.s: no setup screen, no
; GEMDRIVE, ACSI, RTC or pool fix, as the collection's tests ran it. The ST
; boots, TOS runs pre_auto after GEMDOS's init and before booting from disk,
; and floppy.s hooks the disk vectors and boots the game's disk from drive A.
;
; That happens once. At every boot pre_auto first reads the word the RP keeps
; at LAUNCH_ASK_ADDR (console_launch.h): FLOPPY on the first boot after the
; launch, MENU once the floppy has spoken, so a later boot (the reset button)
; asks for md-console instead: three ROM3 reads in a row tell the RP, which
; restarts into the menu, and the ST waits a couple of seconds in its own RAM
; and cold-resets, by when the menu's cartridge is there.
;
; Header format: https://www.atari-forum.com/viewtopic.php?t=14086

ROM4_ADDR           equ $FA0000
FLOPPYEMUL          equ $FA2A00     ; floppy.s, where launch.ld places it

; The boot's question (console_launch.h, test_layout.py): the RP's answer,
; just below the floppy's exchange area, past the image's end (build.sh).
LAUNCH_ASK_ADDR     equ (ROM4_ADDR + $81FC)
LAUNCH_ASK_FLOPPY   equ $464C       ; "FL": run the floppy
LAUNCH_ASK_MENU     equ $4D45       ; "ME": back to md-console
ROM3_ADDR           equ $FB0000
LAUNCH_MENU_SIGNAL_1 equ $4D44      ; read in this order: the RP restarts
LAUNCH_MENU_SIGNAL_2 equ $434E
LAUNCH_MENU_SIGNAL_3 equ $4D4E
; The reset stub runs from here (userfw.s's UFW_RESET_STUB): the cartridge
; answers nothing once the RP restarts.
LAUNCH_RESET_STUB   equ $00077F00
LAUNCH_PRE_RESET_WAIT equ $FFFFF    ; a couple of seconds at 8 MHz (userfw.s)

; From inc/sidecart_functions.s (which floppy.s includes for its command
; senders; this header sends no commands).
_p_cookies              equ $5a0        ; pointer to the system Cookie-Jar
_sysbase                equ $4f2        ; the running TOS's header, its version at +2
TOS_COOKIES             equ $0106       ; the first TOS that sets _p_cookies
COOKIE_JAR_MEGASTE      equ $00010010   ; Mega STE computer
MEGASTE_SPEED_CACHE_REG equ $FFFF8E21   ; Mega STE: bit 0 the cache, bit 1 16 MHz

    include inc/sidecart_macros.s
    include inc/tos.s

; The Drives Emulator's main.s: the Mega STE's setting, given back after.
megaste_hand_back   macro
                    tst.b (sp)
                    beq.s .\@megaste_none
                    move.b 1(sp), MEGASTE_SPEED_CACHE_REG.w
.\@megaste_none:
                    addq.l #2, sp
                    endm

    section
    org ROM4_ADDR
    dc.l $abcdef42                  ; magic number
first:
    dc.l 0                          ; CA_NEXT: no other program
    dc.l $08000000 + pre_auto       ; CA_INIT: after GEMDOS init, before booting from disks
    dc.l 0                          ; CA_RUN
    dc.w GEMDOS_TIME                ; time
    dc.w GEMDOS_DATE                ; date
    dc.l end_pre_auto - pre_auto
    dc.b "LAUNCH",0
    even

pre_auto:
    cmpi.w #LAUNCH_ASK_MENU, LAUNCH_ASK_ADDR
    beq.s back_to_menu
    clr.w -(sp)                     ; the Mega STE's setting, if it is one
    bsr megaste_take                ; at 8 MHz, no cache, as the tests ran
    jsr FLOPPYEMUL                  ; hooks the disk vectors and boots drive A
    megaste_hand_back
    rts

; The Drives Emulator's main.s: on a Mega STE, the speed and cache
; register's setting kept in the word on the stack, then 8 MHz.
megaste_take:
    move.l _sysbase.w, a0           ; before TOS 1.06 _p_cookies may hold
    cmp.w #TOS_COOKIES, 2(a0)       ; an old program's address
    bcs.s .megaste_take_done
    move.l _p_cookies.w, d0
    beq.s .megaste_take_done
    move.l d0, a0
.megaste_take_next:
    move.l (a0)+, d0
    beq.s .megaste_take_done
    cmp.l #'_MCH', d0
    beq.s .megaste_take_mch
    addq.w #4, a0
    bra.s .megaste_take_next
.megaste_take_mch:
    cmp.l #COOKIE_JAR_MEGASTE, (a0)
    bne.s .megaste_take_done
    st 4(sp)                        ; a setting to put back
    move.b MEGASTE_SPEED_CACHE_REG.w, 5(sp)
    bclr #0, MEGASTE_SPEED_CACHE_REG.w
.megaste_take_done:
    rts

; A boot after the game's: tell the RP, then wait in RAM and cold-reset, as
; userfw.s's .cold_reset does. TOS's cold boot sets up everything again.
back_to_menu:
    move.w #$2700, sr
    tst.b ROM3_ADDR + LAUNCH_MENU_SIGNAL_1
    tst.b ROM3_ADDR + LAUNCH_MENU_SIGNAL_2
    tst.b ROM3_ADDR + LAUNCH_MENU_SIGNAL_3
    lea reset_stub(pc), a1
    lea LAUNCH_RESET_STUB, a2
    moveq #((reset_stub_end - reset_stub) / 2) - 1, d0
.copy_reset_stub:
    move.w (a1)+, (a2)+
    dbf d0, .copy_reset_stub
    jmp LAUNCH_RESET_STUB

reset_stub:
    move.l #LAUNCH_PRE_RESET_WAIT, d0
.wait:
    subq.l #1, d0
    bne.s .wait
    clr.l $420.w                    ; memvalid
    clr.l $43A.w                    ; memval2
    clr.l $51A.w                    ; memval3
    movea.l $4.w, a0
    jmp (a0)
reset_stub_end:

end_pre_auto:
    even
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    nop
launch_end:
