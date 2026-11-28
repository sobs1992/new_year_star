#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_random.h"
#include "cJSON.h"
#include "egg.h"
#include "sensor.h"
#include "settings.h"

#define POLL_MS         500
#define ABSENT_GRACE_MS 2000 /* the radar loses a target for a moment now and then: not gone yet */
#define SYNCED_YEAR     2025 /* the clock counts from 1970 until SNTP sets it */
#define EVENT_COUNT     12
#define EVENT_TEXT_SIZE 96   /* Cyrillic is 2 bytes a letter */

static const char *TAG = "egg";

/* EGG_KNOCKn: CMakeLists.txt found assets/egg/knock<n>.mp3 and embedded it */
#ifdef EGG_KNOCK1
extern const uint8_t knock1_mp3_start[] asm("_binary_knock1_mp3_start");
extern const uint8_t knock1_mp3_end[] asm("_binary_knock1_mp3_end");
#endif
#ifdef EGG_KNOCK2
extern const uint8_t knock2_mp3_start[] asm("_binary_knock2_mp3_start");
extern const uint8_t knock2_mp3_end[] asm("_binary_knock2_mp3_end");
#endif

/* Filled in egg_start(), read-only afterwards: no lock needed. size 0: not embedded. */
static egg_clip_t clips[EGG_CLIPS];

/* A knock changes hands between two tasks without a lock: the egg task offers
 * (NONE -> MADE) or withdraws (MADE -> NONE), the player takes (MADE -> TAKEN), the egg task
 * counts it (TAKEN -> NONE). Compare-and-swap makes each step happen once: an offer withdrawn
 * at the moment the player takes it is either taken or withdrawn, never both. */
enum { OFFER_NONE, OFFER_MADE, OFFER_TAKEN };
static atomic_int offer = OFFER_NONE;
/* What is on offer. Written by the egg task only while the offer is NONE, read by the player
 * after it took it: the compare-and-swaps on offer order the two, no lock needed. */
static egg_knock_t offered;
static bool offered_test;
/* The page's test: 0 none, else (clip + 2) << 16 | speed, so that clip -1 fits too */
static atomic_uint test_requested;
static atomic_bool interrupt_music; /* the offer may cut the music short */

static SemaphoreHandle_t lock; /* everything below: the egg task writes, the page reads */
static struct {
    bool synced;
    bool in_window;
    uint32_t present_ms;  /* someone near without a break this long */
    uint16_t distance_cm;
    int period;           /* the evening, see period_of(); -1 until the clock is set */
    uint8_t knocks;       /* this evening */
    bool lucky;           /* a try came out: knock at the next quiet moment while someone is near */
    bool test;            /* the page's test is pending: test_knock */
    egg_knock_t test_knock;
    bool tried;
    TickType_t last_try;
    uint32_t next_try_s;  /* cooldown left */
} st = { .period = -1 };

static struct {
    time_t t;
    char text[EVENT_TEXT_SIZE];
} events[EVENT_COUNT];
static size_t event_total; /* the newest is at (event_total - 1) % EVENT_COUNT */

/* Under lock */
static void add_event(const char *fmt, ...)
{
    size_t i = event_total++ % EVENT_COUNT;
    events[i].t = time(NULL);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(events[i].text, sizeof(events[i].text), fmt, ap);
    va_end(ap);
    ESP_LOGI(TAG, "%s", events[i].text);
}

static uint32_t ms_since(TickType_t from, TickType_t now)
{
    return (uint32_t)(now - from) * portTICK_PERIOD_MS;
}

/* 20..23: 20:00-22:59; 22..2: 22:00-01:59 */
static bool window_has(int hour, int start, int end)
{
    return start < end ? hour >= start && hour < end : hour >= start || hour < end;
}

/* The evening a moment belongs to: the date start_hour hours earlier, so a window past
 * midnight stays one evening (and so does New Year's Eve into January 1st) */
static int period_of(time_t now, int start_hour)
{
    time_t t = now - start_hour * 3600;
    struct tm tm;
    localtime_r(&t, &tm);
    return (tm.tm_year + 1900) * 1000 + tm.tm_yday;
}

static void egg_task(void *arg)
{
    char applied_tz[EGG_TZ_SIZE] = "";
    bool present = false;
    TickType_t present_since = 0, last_near = 0;

    for (;;) {
        egg_settings_t cfg;
        settings_get_egg(&cfg);
        if (strcmp(cfg.tz, applied_tz) != 0) {
            /* Only this task changes TZ; the page's status reads it through localtime_r() */
            setenv("TZ", cfg.tz, 1);
            tzset();
            strlcpy(applied_tz, cfg.tz, sizeof(applied_tz));
        }
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        bool synced = tm.tm_year + 1900 >= SYNCED_YEAR;
        TickType_t tick = xTaskGetTickCount();

        sensor_state_t s;
        sensor_get_state(&s);
        bool near = s.online && s.target != SENSOR_TARGET_NONE && s.distance_cm <= cfg.max_cm;
        if (near) {
            if (!present) {
                present = true;
                present_since = tick;
            }
            last_near = tick;
        } else if (present && ms_since(last_near, tick) > ABSENT_GRACE_MS) {
            present = false;
        }
        uint32_t present_ms = present ? ms_since(present_since, tick) : 0;

        xSemaphoreTake(lock, portMAX_DELAY);

        if (atomic_load(&offer) == OFFER_TAKEN) {
            if (offered_test) {
                st.test = false;
                if (offered.clip < 0) {
                    add_event("Тестовый стук");
                } else {
                    add_event("Прослушивание: knock%d.mp3, скорость %d%%", offered.clip + 1, offered.speed / 10);
                }
            } else {
                st.lucky = false;
                st.knocks++;
                add_event("Стучит: %u-й раз за вечер из %u", st.knocks, cfg.per_night);
            }
            atomic_store(&offer, OFFER_NONE);
        }
        unsigned test = atomic_exchange(&test_requested, 0);
        if (test) {
            /* A newer request replaces one still waiting: the page's last button counts */
            st.test = true;
            st.test_knock = (egg_knock_t){ .clip = (int)(test >> 16) - 2, .speed = test & 0xFFFF };
            if (st.test_knock.clip < 0) {
                add_event("Тест: постучит в ближайшую тишину");
            }
        }

        bool in_window = false;
        if (synced) {
            if (!st.synced) {
                add_event("Время получено");
            }
            int period = period_of(now, cfg.start_hour);
            if (period != st.period) {
                st.period = period;
                st.knocks = 0;
                st.tried = false;
            }
            in_window = window_has(tm.tm_hour, cfg.start_hour, cfg.end_hour);
        }
        if (in_window != st.in_window && synced) {
            if (in_window) {
                add_event("Вечер начался");
            } else {
                add_event("Вечер закончился, стуков: %u", st.knocks);
            }
        }
        if (st.lucky && (!in_window || !cfg.enabled)) {
            st.lucky = false;
            add_event("Тишины так и не было: стук отменён");
        }

        bool cooled = !st.tried || ms_since(st.last_try, tick) >= cfg.cooldown_min * 60000u;
        if (cfg.enabled && in_window && !st.lucky && st.knocks < cfg.per_night && cooled &&
            present_ms >= cfg.present_s * 1000u) {
            st.tried = true;
            st.last_try = tick;
            cooled = false;
            st.lucky = esp_random() % 100 < cfg.chance;
            if (st.lucky) {
                add_event("Кто-то рядом (%u см): выпало, постучит в ближайшую тишину", s.distance_cm);
            } else {
                add_event("Кто-то рядом (%u см): не выпало, шанс %u%%", s.distance_cm, cfg.chance);
            }
        }

        /* Withdrawn once it no longer holds (the music may go on for a while, and the person
         * may leave meanwhile) or when something else is wanted: then offered anew */
        bool want = st.test || (st.lucky && present);
        egg_knock_t knock = st.test ? st.test_knock : (egg_knock_t){ .clip = -1 };
        int expected = OFFER_MADE;
        if (!want || offered_test != st.test || offered.clip != knock.clip || offered.speed != knock.speed) {
            atomic_compare_exchange_strong(&offer, &expected, OFFER_NONE);
        }
        if (want && atomic_load(&offer) == OFFER_NONE) {
            offered = knock;
            offered_test = st.test;
            expected = OFFER_NONE;
            atomic_compare_exchange_strong(&offer, &expected, OFFER_MADE);
        }
        atomic_store(&interrupt_music, want && cfg.interrupt);

        st.synced = synced;
        st.in_window = in_window;
        st.present_ms = present_ms;
        st.distance_cm = near ? s.distance_cm : 0;
        st.next_try_s = cooled ? 0 : (cfg.cooldown_min * 60000u - ms_since(st.last_try, tick)) / 1000;
        xSemaphoreGive(lock);

        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}

bool egg_take(egg_knock_t *out)
{
    int expected = OFFER_MADE;
    if (!atomic_compare_exchange_strong(&offer, &expected, OFFER_TAKEN)) {
        return false;
    }
    *out = offered;
    return true;
}

bool egg_interrupts(void)
{
    return atomic_load(&interrupt_music) && atomic_load(&offer) == OFFER_MADE;
}

bool egg_clip(size_t n, egg_clip_t *out)
{
    if (n >= EGG_CLIPS || clips[n].size == 0) {
        return false;
    }
    *out = clips[n];
    return true;
}

void egg_test(int clip, uint16_t speed)
{
    atomic_store(&test_requested, (unsigned)(clip + 2) << 16 | speed);
}

void egg_start(void)
{
    lock = xSemaphoreCreateMutex();
    assert(lock);

#ifdef EGG_KNOCK1
    clips[0] = (egg_clip_t){ knock1_mp3_start, knock1_mp3_end - knock1_mp3_start };
#endif
#ifdef EGG_KNOCK2
    clips[1] = (egg_clip_t){ knock2_mp3_start, knock2_mp3_end - knock2_mp3_start };
#endif
    for (size_t i = 0; i < EGG_CLIPS; i++) {
        if (clips[i].size) {
            ESP_LOGI(TAG, "Sound knock%u.mp3: %u bytes", (unsigned)i + 1, (unsigned)clips[i].size);
        } else {
            ESP_LOGW(TAG, "Sound knock%u.mp3: not in the firmware", (unsigned)i + 1);
        }
    }

    /* Over the home network; without it there is no clock and the egg waits */
    esp_sntp_config_t sntp_cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    esp_netif_sntp_init(&sntp_cfg);

    /* Its stack can be in PSRAM: it never touches the flash driver */
    xTaskCreateWithCaps(egg_task, "egg", 4096, NULL, 3, NULL, MALLOC_CAP_SPIRAM);
}

/* "d.m H:M" in the star's time zone; empty before the clock was set */
static void format_time(time_t t, const char *fmt, char *out, size_t size)
{
    struct tm tm;
    localtime_r(&t, &tm);
    if (tm.tm_year + 1900 < SYNCED_YEAR || strftime(out, size, fmt, &tm) == 0) {
        out[0] = '\0';
    }
}

void egg_status_json(cJSON *out)
{
    char buf[24];
    format_time(time(NULL), "%Y-%m-%d %H:%M:%S", buf, sizeof(buf));
    cJSON_AddStringToObject(out, "time", buf);

    cJSON *jsounds = cJSON_AddArrayToObject(out, "sounds");
    for (size_t i = 0; i < EGG_CLIPS; i++) {
        cJSON *j = cJSON_CreateObject();
        cJSON_AddNumberToObject(j, "bytes", clips[i].size); /* 0: not in the firmware */
        cJSON_AddItemToArray(jsounds, j);
    }

    /* cJSON allocates under the lock: a few short strings, the egg task can wait */
    xSemaphoreTake(lock, portMAX_DELAY);
    cJSON_AddBoolToObject(out, "synced", st.synced);
    cJSON_AddBoolToObject(out, "in_window", st.in_window);
    cJSON_AddNumberToObject(out, "present_s", st.present_ms / 1000);
    cJSON_AddNumberToObject(out, "distance_cm", st.distance_cm);
    cJSON_AddNumberToObject(out, "knocks", st.knocks);
    cJSON_AddBoolToObject(out, "lucky", st.lucky);
    cJSON_AddBoolToObject(out, "test", st.test);
    cJSON_AddNumberToObject(out, "next_try_s", st.next_try_s);
    cJSON *jevents = cJSON_AddArrayToObject(out, "events");
    size_t n = event_total < EVENT_COUNT ? event_total : EVENT_COUNT;
    for (size_t k = 0; k < n; k++) { /* newest first */
        size_t i = (event_total - 1 - k) % EVENT_COUNT;
        cJSON *j = cJSON_CreateObject();
        format_time(events[i].t, "%d.%m %H:%M", buf, sizeof(buf));
        cJSON_AddStringToObject(j, "time", buf);
        cJSON_AddStringToObject(j, "text", events[i].text);
        cJSON_AddItemToArray(jevents, j);
    }
    xSemaphoreGive(lock);
}
