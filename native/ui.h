// The window side of Blip's app: a small immediate-mode layer over Win32, Direct2D and DirectWrite.
// Blood decides what is on the screen and draws all of it again for each frame; this file knows nothing about clips.
// All sizes are in logical pixels (96 per inch), all colors 0xAARRGGBB without premultiplied alpha, all text UTF-8 as
// pointer and length. Everything is called from one thread.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "frame.h"
#ifdef __cplusplus
extern "C" {
#endif

enum { BU_FLYOUT = 0, BU_WINDOW = 1 }; // over the tray without a title bar / a normal resizable window with its own title bar
enum { BU_KEY_NONE = 0, BU_KEY_ESC, BU_KEY_ENTER, BU_KEY_TAB, BU_KEY_LEFT, BU_KEY_RIGHT, BU_KEY_UP, BU_KEY_DOWN, BU_KEY_HOME,
       BU_KEY_END, BU_KEY_PAGE_UP, BU_KEY_PAGE_DOWN, BU_KEY_DELETE, BU_KEY_BACKSPACE, BU_KEY_SPACE, BU_KEY_BACK /* mouse back button or Alt+Left */ };
enum { BU_CTRL = 1, BU_SHIFT = 2, BU_ALT = 4 };
enum { BU_LEFT = 0, BU_CENTER = 1, BU_RIGHT = 2, BU_WRAP = 4 }; // text flags; without WRAP one line that ends in "..."
enum { BU_ARROW = 0, BU_HAND = 1, BU_TEXT = 2, BU_SIZE_WE = 3, BU_NO_CURSOR = 4 };

typedef struct BuInput { // for one frame; "pressed" and the like are 1 only in the frame it happened
    float width, height;     // of the drawing area
    float x, y;              // mouse, -1 when outside
    float wheel;             // lines, positive is up
    uint32_t down;           // left button held (captured, also outside the window)
    uint32_t pressed, released, double_click, right_pressed;
    uint32_t key;            // BU_KEY_...
    uint32_t vk;             // virtual key code of any key pressed in this frame, for choosing a hotkey
    uint32_t mods;           // BU_CTRL | ...
    uint32_t character;      // typed Unicode character or 0
    uint32_t active;         // the window has the keyboard
    uint32_t maximized;
    uint32_t message;        // value sent with bu_post by another process, or 0
    uint64_t time_ms;        // steady clock
} BuInput;

typedef struct BuVideo { uint32_t ready, playing, ended, failed; uint32_t position_ms, duration_ms; float width, height; /* display size */ } BuVideo;

int32_t bu_open(uint32_t mode, float width, float height); // 0 if it failed
// Waits until there is something to do (input, a bu_wake time, a loaded thumbnail, a new video frame), then starts a frame.
// 0 when the window was closed; then call bu_close. One input event per frame: several in the queue give several frames.
int32_t bu_begin(BuInput *in);
void bu_end(void);
void bu_close(void);
void bu_wake(uint32_t ms);               // draw again after this many ms even without input (animations)
void bu_mode(uint32_t mode, float width, float height); // changes flyout to window or back
void bu_title(float x, float y, float w, float h); // this area moves the window (call each frame), except where bu_hole says
void bu_hole(float x, float y, float w, float h);
void bu_minimize(void);
void bu_maximize(void);                  // or restore
void bu_full(uint32_t on);               // the window covers its whole screen, or goes back to how it was
void bu_cursor(uint32_t cursor);         // for this frame
int32_t bu_post(uint32_t message);       // to a running app of the user, 1 if there was one (it also comes to the front)

void bu_rect(float x, float y, float w, float h, float radius, uint32_t color);
void bu_gradient(float x, float y, float w, float h, float radius, uint32_t top, uint32_t bottom);
void bu_border(float x, float y, float w, float h, float radius, float thick, uint32_t color);
void bu_line(float x1, float y1, float x2, float y2, float thick, uint32_t color);
void bu_circle(float x, float y, float radius, uint32_t color);
void bu_logo(float x, float y, float size, uint32_t color); // the "b" of icon/logo.svg; color 0 is its own gradient
// weight 400, 600 or 700. Vertically centered in h. Returns the width used.
float bu_text(float x, float y, float w, float h, const uint8_t *text, size_t length, float size, uint32_t weight, uint32_t color, uint32_t flags);
float bu_text_width(const uint8_t *text, size_t length, float size, uint32_t weight);
float bu_text_height(const uint8_t *text, size_t length, float size, uint32_t weight, float width); // wrapped
void bu_icon(uint32_t glyph, float x, float y, float size, uint32_t color); // Segoe Fluent Icons (or MDL2), centered in a size*size box
void bu_push_clip(float x, float y, float w, float h, float radius);
void bu_pop_clip(void);
void bu_push_opacity(float opacity);
void bu_pop_opacity(void);

// A picture out of a clip at a time, loaded in the background at low priority and kept in a small cache. Fills the box and
// cuts what is too much. 0 while it is not there yet (nothing is drawn). `stretch` shows it as recorded, ignoring pixel shape.
int32_t bu_thumb(const uint8_t *path, size_t length, uint32_t at_ms, float x, float y, float w, float h, float radius);
void bu_forget(const uint8_t *path, size_t length); // the file changed or is gone: drop its pictures and close it

int32_t bu_video_open(const uint8_t *path, size_t length); // paused on its first frame
void bu_video_close(void);              // also lets go of the file
void bu_video_play(uint32_t play);
void bu_video_seek(uint32_t ms);        // exact, also while dragging: only the newest wish counts
void bu_video_volume(float volume);     // 0 to 1
void bu_video_levels(uint32_t stems, float game, float chat, float mic); // see BcClip; 1 is as recorded
void bu_video_state(BuVideo *out);
void bu_video_draw(float x, float y, float w, float h, float radius); // fitted in the box with its shape kept, black around
void bu_video_frame(float x, float y, float w, float h, float radius, const BcFrame *frame); // as bc_reframe would make it

// Plays a video that is still being made (see project.h) in the place of the one of bu_video_open. Describe it with bu_show_new,
// the pieces each followed by its effects, and the music; bu_show_done starts using it. Do this again after every change, also
// many times a second while something is dragged: what is open and did not change stays open. All times of bu_video_seek and
// bu_video_state are then those of the new video. bu_video_play, _volume and _close work as always. A clip that is missing or
// can't be read is black and silent, never "failed". bu_forget of one of its files ends all of it, until the next bu_show_done.
void bu_show_new(void);
void bu_show_piece(const uint8_t *path, size_t length, uint32_t from_ms, uint32_t to_ms, uint32_t volume);
void bu_show_effect(uint32_t from_ms, uint32_t to_ms, uint32_t speed, float zoom, float x, float y); // of the last piece
void bu_show_music(const uint8_t *path, size_t length, uint32_t volume, uint32_t clip_volume, uint32_t fade);
void bu_show_done(uint32_t at_ms);       // and goes to this time if it is not playing
// Fitted in the box with black around. `shape` is width by height of the new video, 0 that of the first clip. `plain` leaves out
// the zoom, for aiming it.
void bu_show_draw(float x, float y, float w, float h, float radius, float shape, uint32_t plain);
// Draws how loud a sound file is over its first `ms` as thin bars, loaded in the background. 0 while that is not there yet.
int32_t bu_wave(const uint8_t *path, size_t length, uint32_t ms, float x, float y, float w, float h, uint32_t color);
// Lets the user choose a sound file. The dialog is open for a while; then the path comes from bu_chosen (its length, 0 if none
// yet or cancelled, each only once).
void bu_choose_sound(void);
size_t bu_chosen(uint8_t *out, size_t room);

#ifdef __cplusplus
}
#endif
