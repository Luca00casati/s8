/* editor.h - state shared by the editor's files: editor.c (keys, main),
 * edit.c (the song being edited), draw.c (the screens), term.c (terminal). */
#ifndef S8_EDITOR_H
#define S8_EDITOR_H
#include "gbtrack.h"
#include "s8audio.h"
#include "term.h"
#include <stddef.h>
#include <stdint.h>

#define RATE 44100

enum { SCR_SONG, SCR_CHAIN, SCR_PHRASE, SCR_INSTR, SCR_TABLE, SCR_GROOVE,
       SCR_WAVE, SCR_SYNTH, SCR_KIT, SCR_PROJECT, SCR_COUNT };


extern const char *const SCR_NAME[SCR_COUNT];
extern const int SCR_ITEMS[SCR_COUNT];
extern const char *const CH_NAME[GBT_CHANNELS];
extern GbtSong song;                      /* the song being edited (UI thread) */
extern GbtSong defsong;                   /* defaults, to find unused items   */
extern S8Status st;

enum { P_NONE, P_OPEN, P_SAVE, P_EXPORT, P_STEMS, P_KITWAV, P_KITNAME, P_SAY };



typedef struct {
    int screen;
    int row[SCR_COUNT], col[SCR_COUNT];
    int item[SCR_COUNT];
    int song_top;
    int back[16], nback;
    int channel, octave, last_instr;
    uint8_t model;
    char path[512];
    int dirty, just_loaded, quit, quit_armed, help, no_record, follow;
    char msg[160];
    int msg_warn;
    int prompt; char prompt_label[96]; char prompt_buf[512];
    int clip_kind, clip_len; uint8_t clip[512];
    int last_clip;                       /* CLIP_ITEM or CLIP_BLOCK: what Ctrl-V pastes */
    int sel, sel_screen, sel_item, sel_row, sel_col;    /* block selection anchor */
} EdState;
extern EdState ed;

enum { C_NONE, C_HEX, C_NOTE, C_CMD, C_ENUM, C_DEC, C_ACTION };

typedef struct {
    int type;
    uint8_t *p;            /* edited byte (cmd: its letter)            */
    int *ip;               /* int field (tempo)                        */
    int nib;               /* 1 = high nibble, 2 = low nibble          */
    int min, max, none_ok, wrap;
    const char *const *names; int nnames;
    int link;              /* screen opened by Enter, or -1            */
    uint8_t *param;        /* cmd: its parameter                       */
    uint8_t *owner;        /* parameter: its command letter (empty if 0) */
    const char *label, *help;
} Cell;

typedef struct {
    const char *label; size_t off; int type, max, none_ok, wrap;
    const char *const *names; int nnames; int link; const char *help;
} InstrField;

void message(int warn, const char *fmt, ...);
void edit_begin(void);
void edit_end(void);
void undo(int redo);
Cell get_cell(int s, int row, int col);
int cell_get(const Cell *c);
void cell_set(const Cell *c, int v);
void note_name(int n, char *buf);
void cell_text(const Cell *c, char *buf);
void new_item(const Cell *c, int clone);
void go(int scr, int push);
void go_back(void);
void open_link(const Cell *c);
void save_to(const char *path);
void start_prompt(int kind, const char *label, const char *initial);
void prompt_key(int k);
void preview(int note, int instr);
int edit_cell(const Cell *c, int k);
void move_cursor(int dr, int dc);
int sel_live(void);
int in_sel(int row, int col);
void sel_start(void);
void sel_all(void);
int sel_key(int k);
void copy_paste(int paste);
void draw(void);
extern const InstrField IFIELD[];
extern const int N_IFIELD;
extern const InstrField SFIELD[];
extern const int N_SFIELD;
extern const char *const MODEL_NAMES[];
extern const char *const CMD_HELP[26];
void undo_free(void);
#endif
