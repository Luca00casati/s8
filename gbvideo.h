/* gbvideo.h - the picture unit (PPU) of a GbSys. Internal to gbsys.c.
 *
 * Timing (LY, STAT, interrupts, HBlank) always runs. Pixels are only made when
 * GbSys.screen is set, and never change what the game does.
 */
#ifndef GBVIDEO_H
#define GBVIDEO_H
#include "gbsys.h"

#define GB_FRAME_CLOCKS 70224          /* one video frame */
#define GB_LINE_CLOCKS  456

/* s->lcd_clock reached s->lcd_next: go to the next mode or line */
void gb_video_event(GbSys *s);
/* s->lcd_clock was set by hand: find the mode and line it belongs to */
void gb_video_place(GbSys *s);
/* draw the current line up to this moment: call before anything that changes
   how the rest of it looks */
void gb_video_sync(GbSys *s);
/* the LCD interrupt line, after STAT, LYC or the mode changed */
void gb_video_stat(GbSys *s);
/* the low 3 bits of STAT as the CPU reads them */
int  gb_video_status(const GbSys *s);
/* LCDC bit 7 changed */
void gb_video_power(GbSys *s, int on);
/* one 16-byte block of CGB HBlank DMA (in gbsys.c) */
void gb_sys_hblank_dma(GbSys *s);
#endif
