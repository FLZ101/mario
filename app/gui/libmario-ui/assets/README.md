# `libmario-ui` Assets

These source assets are copied into the shared ramdisk image.

- `fonts/`: DejaVu Sans and DejaVu Sans Mono faces for desktop text,
  DejaVu Sans Mono Nerd Font for terminal icons, Sarasa Gothic SC for CJK
  fallback, color Noto Emoji for emoji fallback, and monochrome Noto Emoji as
  a secondary fallback.
- The ramdisk build copies the fonts and their license notices to
  `/usr/share/fonts/`.

The upstream versions, source URLs, licenses, and SHA-256 checksums are recorded
in `fonts/FONT-VERSION.txt`. Font fallback is per Unicode codepoint; shaping
multi-codepoint emoji sequences is not provided.
