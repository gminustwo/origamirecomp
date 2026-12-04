# System fonts

Paper Mario: The Origami King draws its text with the fonts in its own game files, so nothing is needed here. If
the game asks for the Switch's built-in system font (which isn't part of the game files), OrigamiRecomp uses Hiragino
Sans (built into macOS, the same style of Japanese gothic as the Switch's Morisawa UD Shin Go), then Arial.

For the exact look there, put your own copies of the system fonts here:

- `nintendo_udsg-r_std_003.bfttf`: the main font (a `.ttf` with the same name, or spelled `nintendo_udsgr_std_003`, also works)
- `nintendo_ext_003.bfttf`: button glyphs (optional)

`LARECOMP_FONT=<file>` overrides everything (.ttf / .otf / .ttc / .bfttf).
