/*
******************************************************************************
**
**  K10 Pro application layout for PY32F071xB.
**
**  Stock bootloader and its identity record occupy 0x08000000..0x08001FFF.
**  The application must start at 0x08002000 and may use Flash up to, but not
**  including, 0x0801FF00. This yields a 122624-byte application window.
**
******************************************************************************
*/

/* Entry Point */
ENTRY(Reset_Handler)

/* Highest address of the user mode stack */
_estack = ORIGIN(RAM) + LENGTH(RAM);
_Min_Heap_Size = DEFINED(__min_heap_size) ? __min_heap_size : 0x200;
_Min_Stack_Size = 0x400;

/* Specify the memory areas */
MEMORY
{
RAM (xrw)       : ORIGIN = 0x20000000, LENGTH = 16K
FLASH (rx)      : ORIGIN = 0x08002000, LENGTH = 122624
/* Link-only address for firmware assets. The K10Pro preset keeps this feature
   disabled so no asset pack is written. */
FW_ASSETS (r)   : ORIGIN = 0x90000000, LENGTH = 16K - 32
}

/* Define output sections */
SECTIONS
{
  .isr_vector :
  {
    . = ALIGN(4);
    KEEP(*(.isr_vector))
    . = ALIGN(4);
  } >FLASH

  .text :
  {
    . = ALIGN(4);
    *(.text)
    *(.text*)
    *(.glue_7)
    *(.glue_7t)
    *(.eh_frame)

    KEEP (*(.init))
    KEEP (*(.fini))

    . = ALIGN(4);
    _etext = .;
  } >FLASH

  .rodata :
  {
    . = ALIGN(4);
    *(.rodata)
    *(.rodata*)
    . = ALIGN(4);
  } >FLASH

  .note.gnu.build-id :
  {
    . = ALIGN(4);
    __fw_build_id = .;
    KEEP(*(.note.gnu.build-id))
  } >FLASH

  .fw_assets :
  {
    __fw_assets_start = .;
    *(.fw_assets)
    *(.fw_assets.*)
    __fw_assets_end = .;
  } >FW_ASSETS

  .ARM.extab   : { *(.ARM.extab* .gnu.linkonce.armextab.*) } >FLASH
  .ARM : {
    __exidx_start = .;
    *(.ARM.exidx*)
    __exidx_end = .;
  } >FLASH

  .preinit_array :
  {
    PROVIDE_HIDDEN (__preinit_array_start = .);
    KEEP (*(.preinit_array*))
    PROVIDE_HIDDEN (__preinit_array_end = .);
  } >FLASH
  .init_array :
  {
    PROVIDE_HIDDEN (__init_array_start = .);
    KEEP (*(SORT(.init_array.*)))
    KEEP (*(.init_array*))
    PROVIDE_HIDDEN (__init_array_end = .);
  } >FLASH
  .fini_array :
  {
    PROVIDE_HIDDEN (__fini_array_start = .);
    KEEP (*(SORT(.fini_array.*)))
    KEEP (*(.fini_array*))
    PROVIDE_HIDDEN (__fini_array_end = .);
  } >FLASH

  _sidata = LOADADDR(.data);

  .data :
  {
    . = ALIGN(4);
    _sdata = .;

    *(.RamFunc)
    *(.RamFunc*)

    *(.data)
    *(.data*)

    . = ALIGN(4);
    _edata = .;
  } >RAM AT> FLASH

  .noncacheable (NOLOAD) :
  {
    . = ALIGN(4);
    _sbss = .;
    __bss_start__ = _sbss;
    *(.noncacheable)
    *(.noncacheable*)
    . = ALIGN(4);
  } >RAM

  /* Keep the legacy multiboot section declarations harmless: the K10Pro preset
     never enables multiboot, so these sections remain empty. */
  ASSERT((ADDR(.noncacheable) + SIZEOF(.noncacheable)) <= (ORIGIN(RAM) + 0x280),
         "RAM before the overlay exceeds the fixed 0x280 anchor - raise MB_OVERLAY_VMA")
  OVERLAY (ORIGIN(RAM) + 0x280) : NOCROSSREFS AT (LOADADDR(.data) + SIZEOF(.data))
  {
    .mb_ramfunc
    {
      . = ALIGN(4);
      __mb_ramfunc_start = .;
      KEEP(*(.MBRamFunc))
      KEEP(*(.MBRamFunc*))
      . = ALIGN(4);
      __mb_ramfunc_end = .;
    }

    .mb_workspace
    {
      . = ALIGN(4);
      __mb_workspace_start = .;
      KEEP(*(.bss.mb_workspace))
      KEEP(*(.bss.mb_workspace*))
      . = ALIGN(4);
      __mb_workspace_end = .;
    }
  } >RAM

  __mb_ramfunc_load_start = LOADADDR(.mb_ramfunc);
  __mb_ramfunc_size = SIZEOF(.mb_ramfunc);
  __mb_workspace_size = SIZEOF(.mb_workspace);

  ASSERT(__mb_ramfunc_size <= __mb_workspace_size,
         "Multiboot RAM stub does not fit in PY25Q16 sector-cache overlay")
  ASSERT((__mb_ramfunc_size == 0) || (__mb_workspace_size == 0x1000),
         "Multiboot overlay workspace is not the 4 KiB sector cache")
  ASSERT((__mb_ramfunc_size == 0) ||
         (ADDR(.mb_ramfunc) == ADDR(.mb_workspace)),
         "Multiboot RAM stub and workspace do not share the same VMA")
  ASSERT((__mb_ramfunc_size == 0) ||
         (LOADADDR(.mb_ramfunc) != ADDR(.mb_ramfunc)),
         "Multiboot RAM stub load and execution addresses must differ")
  ASSERT((LOADADDR(.mb_ramfunc) + SIZEOF(.mb_ramfunc)) <=
         (ORIGIN(FLASH) + LENGTH(FLASH)),
         "FLASH overflowed by multiboot RAM-stub load image")

  _eflash_used = LOADADDR(.mb_ramfunc) + SIZEOF(.mb_ramfunc);

  . = ALIGN(4);
  .bss :
  {
    *(.bss)
    *(.bss*)
    *(COMMON)

    . = ALIGN(4);
    _ebss = .;
    __bss_end__ = _ebss;
  } >RAM

  ._user_heap_stack :
  {
    . = ALIGN(8);
    PROVIDE ( end = . );
    PROVIDE ( _end = . );
    . = . + _Min_Heap_Size;
    . = . + _Min_Stack_Size;
    . = ALIGN(8);
  } >RAM

  /DISCARD/ :
  {
    libc.a ( * )
    libm.a ( * )
    libgcc.a ( * )
  }

  .ARM.attributes 0 : { *(.ARM.attributes) }
}
