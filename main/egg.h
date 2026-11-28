#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The easter egg: in the evening, when someone stays by the star, sometimes it knocks as if
 * at a window. This module keeps the clock (SNTP) and decides when; the player plays the
 * knocks at its next quiet moment (egg_take()). Set on the hidden page /easter-egg. */

#define EGG_CLIPS 2 /* assets/egg/knock1.mp3, knock2.mp3: each a series of knocks */

typedef struct {
    const uint8_t *mp3; /* embedded in the firmware: in flash */
    size_t size;
} egg_clip_t;

/* What the player is to play */
typedef struct {
    int8_t clip;    /* -1: a whole performance; else just this sound (the page's listening) */
    uint16_t speed; /* per mille of normal, with clip >= 0 */
} egg_knock_t;

/* SNTP and the task that decides; needs wifi_start() and sensor_start() done */
void egg_start(void);

/* The player, at a quiet moment (waiting for the sensor, stopped, a pause after a track,
 * music it has just cut short for egg_interrupts()): true when it should knock now. Each
 * true is one performance. */
bool egg_take(egg_knock_t *out);

/* The player, every frame of its own music (not of a cast): true when it should stop the
 * track or the radio now to knock ("interrupt" setting, and a knock is on offer) */
bool egg_interrupts(void);

/* Sound n < EGG_CLIPS; false when its file was not there at build time */
bool egg_clip(size_t n, egg_clip_t *out);

/* Hidden page: clip -1 is "knock now", a whole performance; clip >= 0 plays just that sound at
 * speed per mille. At the next quiet moment (or cutting the music short, as set), whatever the
 * time and the sensor. */
void egg_test(int clip, uint16_t speed);

struct cJSON;
/* "status" of /api/egg: the clock, what the conditions are now, the recent events */
void egg_status_json(struct cJSON *out);
