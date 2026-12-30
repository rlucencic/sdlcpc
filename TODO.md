# sdlcpc to-do

## Roadmap (2026-12-30)

- [x] Expose selectable CRTC types (Type 0 / 1 / 2) on the setup screen. (Done 2026-12-30: `cpc_config_t.crtc_type` in `esp32cpc` with Type 0 HD6845S, Type 1 UM6845R VBlank status, and Type 2 MC6845 readback; `CRTC` choice row in `sdlcpc`.)
- [x] Add Plus border sprites support. (Done 2026-12-30: removed active-area sprite clipping and enabled sprite rendering on border scanlines using `last_disp_x0` in `esp32cpc/video.c`.)
- [ ] Add floppy rotation timing for copy-protected `.dsk` titles.
