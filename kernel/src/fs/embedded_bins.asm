[bits 64]

section .rodata
global embedded_hello_elf
global embedded_hello_elf_size
global embedded_counter_elf
global embedded_counter_elf_size
global embedded_py_elf
global embedded_py_elf_size
global embedded_snake_elf
global embedded_snake_elf_size
global embedded_tetris_elf
global embedded_tetris_elf_size
global embedded_pong_elf
global embedded_pong_elf_size
global embedded_breakout_elf
global embedded_breakout_elf_size
global embedded_player_elf
global embedded_player_elf_size
global embedded_writer_elf
global embedded_writer_elf_size
global embedded_htmled_elf
global embedded_htmled_elf_size
global embedded_calc_elf
global embedded_calc_elf_size
global embedded_paint_elf
global embedded_paint_elf_size
global embedded_browser_elf
global embedded_browser_elf_size
global embedded_viewer_elf
global embedded_viewer_elf_size
global embedded_ray3d_elf
global embedded_ray3d_elf_size
global embedded_studio_elf
global embedded_studio_elf_size
global embedded_bootx64_efi
global embedded_bootx64_efi_size
global embedded_marinios_logo
global embedded_marinios_logo_size

align 16
embedded_hello_elf:
    incbin "build/user/hello.elf"
embedded_hello_elf_end:
embedded_hello_elf_size:
    dq embedded_hello_elf_end - embedded_hello_elf

align 16
embedded_counter_elf:
    incbin "build/user/counter.elf"
embedded_counter_elf_end:
embedded_counter_elf_size:
    dq embedded_counter_elf_end - embedded_counter_elf

align 16
embedded_py_elf:
    incbin "build/user/py.elf"
embedded_py_elf_end:
embedded_py_elf_size:
    dq embedded_py_elf_end - embedded_py_elf

align 16
embedded_snake_elf:
    incbin "build/user/snake.elf"
embedded_snake_elf_end:
embedded_snake_elf_size:
    dq embedded_snake_elf_end - embedded_snake_elf

align 16
embedded_tetris_elf:
    incbin "build/user/tetris.elf"
embedded_tetris_elf_end:
embedded_tetris_elf_size:
    dq embedded_tetris_elf_end - embedded_tetris_elf

align 16
embedded_pong_elf:
    incbin "build/user/pong.elf"
embedded_pong_elf_end:
embedded_pong_elf_size:
    dq embedded_pong_elf_end - embedded_pong_elf

align 16
embedded_breakout_elf:
    incbin "build/user/breakout.elf"
embedded_breakout_elf_end:
embedded_breakout_elf_size:
    dq embedded_breakout_elf_end - embedded_breakout_elf

align 16
embedded_player_elf:
    incbin "build/user/player.elf"
embedded_player_elf_end:
embedded_player_elf_size:
    dq embedded_player_elf_end - embedded_player_elf

align 16
embedded_writer_elf:
    incbin "build/user/writer.elf"
embedded_writer_elf_end:
embedded_writer_elf_size:
    dq embedded_writer_elf_end - embedded_writer_elf

align 16
embedded_htmled_elf:
    incbin "build/user/htmled.elf"
embedded_htmled_elf_end:
embedded_htmled_elf_size:
    dq embedded_htmled_elf_end - embedded_htmled_elf

align 16
embedded_calc_elf:
    incbin "build/user/calc.elf"
embedded_calc_elf_end:
embedded_calc_elf_size:
    dq embedded_calc_elf_end - embedded_calc_elf

align 16
embedded_paint_elf:
    incbin "build/user/paint.elf"
embedded_paint_elf_end:
embedded_paint_elf_size:
    dq embedded_paint_elf_end - embedded_paint_elf

align 16
embedded_browser_elf:
    incbin "build/user/browser.elf"
embedded_browser_elf_end:
embedded_browser_elf_size:
    dq embedded_browser_elf_end - embedded_browser_elf

align 16
embedded_viewer_elf:
    incbin "build/user/viewer.elf"
embedded_viewer_elf_end:
embedded_viewer_elf_size:
    dq embedded_viewer_elf_end - embedded_viewer_elf

align 16
embedded_ray3d_elf:
    incbin "build/user/ray3d.elf"
embedded_ray3d_elf_end:
embedded_ray3d_elf_size:
    dq embedded_ray3d_elf_end - embedded_ray3d_elf

align 16
embedded_studio_elf:
    incbin "build/user/studio.elf"
embedded_studio_elf_end:
embedded_studio_elf_size:
    dq embedded_studio_elf_end - embedded_studio_elf

align 16
embedded_bootx64_efi:
    incbin "limine/BOOTX64.EFI"
embedded_bootx64_efi_end:
embedded_bootx64_efi_size:
    dq embedded_bootx64_efi_end - embedded_bootx64_efi

align 16
embedded_marinios_logo:
    incbin "assets/marinios-logo.png"
embedded_marinios_logo_end:
embedded_marinios_logo_size:
    dq embedded_marinios_logo_end - embedded_marinios_logo
