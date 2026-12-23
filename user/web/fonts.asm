; Fonts of the browser (see tools/gen_web_fonts.py); assembled from the project root
bits 64
section .rodata

global font_sans
align 16
font_sans:
    incbin "user/web/fonts/sans.ttf"

global font_sansb
align 16
font_sansb:
    incbin "user/web/fonts/sansb.ttf"

global font_sansi
align 16
font_sansi:
    incbin "user/web/fonts/sansi.ttf"

global font_sansbi
align 16
font_sansbi:
    incbin "user/web/fonts/sansbi.ttf"

global font_serif
align 16
font_serif:
    incbin "user/web/fonts/serif.ttf"

global font_serifb
align 16
font_serifb:
    incbin "user/web/fonts/serifb.ttf"

global font_serifi
align 16
font_serifi:
    incbin "user/web/fonts/serifi.ttf"

global font_serifbi
align 16
font_serifbi:
    incbin "user/web/fonts/serifbi.ttf"

global font_mono
align 16
font_mono:
    incbin "user/web/fonts/mono.ttf"

global font_monob
align 16
font_monob:
    incbin "user/web/fonts/monob.ttf"

global font_symbols
align 16
font_symbols:
    incbin "user/web/fonts/symbols.ttf"
