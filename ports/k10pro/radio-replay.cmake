# SPDX-License-Identifier: Apache-2.0
# Preserve the keypad-to-UI symbols used by the ARM replay with K10ProFt8Tx.
set_source_files_properties(
    "${CMAKE_SOURCE_DIR}/App/app/app.c"
    "${CMAKE_SOURCE_DIR}/App/board.c"
    "${CMAKE_SOURCE_DIR}/App/ui/fmradio.c"
    PROPERTIES COMPILE_OPTIONS "-fno-lto"
)
add_link_options("-Wl,--undefined=BK4819_Init")
