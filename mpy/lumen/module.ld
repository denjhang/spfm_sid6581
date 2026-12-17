ENTRY(mpy_init)
mp_fun_table = 0;
mp_native_qstr_table = 0;
SECTIONS {
  .text 0 : {
    LONG(0)
    *(.text.mpy_init)
    *(.text* .rodata* .data* .bss* COMMON)
    . = ALIGN(4);
  }
  /DISCARD/ : { *(.ARM.exidx* .ARM.extab* .comment .note*) }
}
