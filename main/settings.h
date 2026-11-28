#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "storage.h"

#define SETTINGS_MAX_TRACKS 32
#define SETTINGS_MAX_LEDS   300

/* JSON keys, ranges and defaults of the fields below: the field tables in settings.c */

typedef struct {
    bool enabled;
    uint8_t repeat;    /* times in a row */
    uint8_t volume;    /* percent; above 100 clips on loud peaks */
    uint32_t pause_ms; /* silence after the last repeat */
} track_settings_t;

typedef enum {
    PLAYER_MODE_PLAYLIST,
    PLAYER_MODE_RADIO,
    PLAYER_MODE_COUNT,
} player_mode_t;

typedef enum {
    LIGHT_RED,   /* one channel follows the loudness */
    LIGHT_GREEN,
    LIGHT_BLUE,
    LIGHT_RGB,   /* bass -> red, mids -> green, highs -> blue */
} light_color_t;

/* Light music, separate for each player mode */
typedef struct {
    uint8_t color;             /* light_color_t */
    uint8_t min_brightness;    /* background glow while playing */
    uint8_t max_brightness;
    uint8_t idle_brightness;   /* glow in a pause after a track, while waiting for the sensor or stopped */
    uint16_t attack_ms;        /* rise time constant */
    uint16_t release_ms;       /* fall time constant */
    uint16_t gain_halflife_ms; /* auto gain: how fast the peak level is forgotten */
} light_settings_t;

typedef struct {
    uint16_t count;
    light_settings_t light[PLAYER_MODE_COUNT]; /* by player_mode_t */
} led_settings_t;

typedef enum {
    SENSOR_TRIGGER_MOTION,   /* moving target only */
    SENSOR_TRIGGER_PRESENCE, /* moving or stationary target */
} sensor_trigger_t;

typedef struct {
    bool enabled;         /* false: playlist loops without waiting */
    uint8_t trigger;      /* sensor_trigger_t */
    uint8_t max_gate;     /* farthest radar gate, 0.75 m each */
    uint8_t sensitivity;  /* radar energy threshold 0..100, lower is more sensitive */
    uint16_t cooldown_s;  /* from the end of a cycle to the next trigger */
} sensor_settings_t;

typedef struct {
    uint8_t sensor_cycles; /* passes over the playlist after a sensor trigger */
} playlist_settings_t;

#define RADIO_MAX_STATIONS  16
#define RADIO_NAME_SIZE     48
#define RADIO_URL_SIZE      256

typedef struct {
    char name[RADIO_NAME_SIZE];
    char url[RADIO_URL_SIZE]; /* http:// or https://, MP3/AAC stream or .m3u/.pls */
} radio_station_t;

typedef struct {
    radio_station_t stations[RADIO_MAX_STATIONS];
    uint8_t station_count;
    int8_t current;          /* index into stations, -1 when none */
    uint8_t volume;          /* percent */
    uint16_t sensor_minutes; /* how long to play after a sensor trigger */
} radio_settings_t;

#define SPOTIFY_KEY_SIZE 33 /* Client ID / Secret: 32 hex digits */

/* Casting from phones */
typedef struct {
    bool dlna;    /* DLNA / UPnP media renderer, mostly Android */
    bool airplay; /* AirPlay 1, iPhone / Mac */
    bool spotify; /* Spotify Connect: Premium account, plus a developer app's keys below */
    char spotify_client_id[SPOTIFY_KEY_SIZE];     /* empty when not set */
    char spotify_client_secret[SPOTIFY_KEY_SIZE]; /* never sent to the web page */
} cast_settings_t;

#define EGG_TZ_SIZE 33

/* The easter egg (egg.c): knocks in the evening when someone stays by the star. Set on the
 * hidden page /easter-egg only: the settings the main page gets leave it out. */
typedef struct {
    bool enabled;
    uint8_t start_hour;    /* local time, the end hour not included: 20..23 is 20:00-22:59; */
    uint8_t end_hour;      /* end < start wraps past midnight */
    uint16_t present_s;    /* someone within max_cm this long without a break */
    uint16_t max_cm;
    uint8_t chance;        /* percent per try */
    uint8_t per_night;     /* knocks per evening at most */
    uint16_t cooldown_min; /* between tries, lucky or not */
    uint8_t volume;        /* percent */
    bool interrupt;        /* cut the star's own music short to knock; casts never */
    uint8_t speed_spread;  /* percent: each series a random speed within +-this (pitch too) */
    char tz[EGG_TZ_SIZE];  /* POSIX TZ string, the sign reversed: "MSK-3" is UTC+3 */
} egg_settings_t;

/* List the MP3 files in storage, then load settings from NVS or fall back to defaults.
 * Needs nvs_flash_init and storage_init done. */
void settings_init(void);

/* Tracks are the MP3 files in storage, sorted by name; settings are kept per file name */
size_t settings_track_count(void);
/* false when index is past the end (the list may shrink while iterating) */
bool settings_get_track(size_t index, char name[TRACK_NAME_SIZE], track_settings_t *out);
bool settings_find_track(const char *name, track_settings_t *out);
/* A file was added to / removed from storage */
esp_err_t settings_add_track(const char *name);
void settings_remove_track(const char *name);

void settings_get_led(led_settings_t *out);
/* Changes on every LED settings or player mode update, to re-read them cheaply */
uint32_t settings_led_version(void);

/* Sensor settings of the current player mode: each mode has its own */
void settings_get_sensor(sensor_settings_t *out);
/* Changes only when parameters stored in the radar itself change (gate, sensitivity),
 * also by a mode switch to different ones */
uint32_t settings_radar_version(void);

void settings_get_cast(cast_settings_t *out);

void settings_get_egg(egg_settings_t *out);
struct cJSON;
/* For the hidden page: adds "settings" (the egg's values) and "limits" to out */
void settings_egg_json(struct cJSON *out);
/* Validate the hidden page's values and save them; err gets a reason on failure. No
 * revision: only that page edits them. */
esp_err_t settings_egg_from_json(const char *json, char *err, size_t err_len);

player_mode_t settings_get_mode(void);
uint8_t settings_get_playlist_cycles(void);
/* false when no station is selected */
bool settings_get_current_station(radio_station_t *out);
/* Select the station after the current one (after the last: the first) and save, from any
 * task. false when there are fewer than two stations. */
bool settings_next_station(void);
uint8_t settings_get_radio_volume(void);
uint16_t settings_get_radio_minutes(void);

/* Called after the web page changed the settings, in its task (httpd): for modules that get
 * their configuration pushed instead of reading it here. One listener. */
void settings_on_change(void (*changed)(void));

/* JSON of all settings; for_ui adds value limits, file sizes and storage usage and leaves out
 * the easter egg. Caller frees. */
char *settings_to_json(bool for_ui);
/* Validate the whole document, apply and save to NVS; err gets a reason on failure.
 * The document must carry the current "revision" (from settings_to_json(true)),
 * otherwise ESP_ERR_INVALID_STATE: it was edited from outdated settings. */
esp_err_t settings_from_json(const char *json, char *err, size_t err_len);
uint32_t settings_revision(void);
