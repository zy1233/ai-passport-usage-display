// main/usage_nav.c —— 见 usage_nav.h。
#include "usage_nav.h"

void usage_nav_init(usage_nav_t *nav, int64_t now_ms) {
    nav->page = USAGE_PAGE_OVERVIEW;
    nav->screen = USAGE_SCREEN_ON;
    nav->last_activity_ms = now_ms;
}

static usage_page_t step(usage_page_t page, int delta) {
    int p = ((int)page + delta) % (int)USAGE_PAGE_COUNT;
    if (p < 0) p += (int)USAGE_PAGE_COUNT;
    return (usage_page_t)p;
}

usage_nav_result_t usage_nav_key(usage_nav_t *nav, usage_key_t key,
                                 usage_key_event_t event, int64_t now_ms) {
    usage_nav_result_t r = { false, false };
    nav->last_activity_ms = now_ms;

    if (nav->screen != USAGE_SCREEN_ON) {
        // 暗屏/关屏时第一下只负责点亮,避免用户看不见就翻了页。
        nav->screen = USAGE_SCREEN_ON;
        r.screen_changed = true;
        return r;
    }

    const usage_page_t before = nav->page;
    const int steps = event == USAGE_KEY_DOUBLE ? 2 : 1;
    switch (key) {
    case USAGE_KEY_UP:
        if (event != USAGE_KEY_LONG) nav->page = step(nav->page, -steps);
        break;
    case USAGE_KEY_DOWN:
        if (event != USAGE_KEY_LONG) nav->page = step(nav->page, steps);
        break;
    case USAGE_KEY_OK:
        if (event == USAGE_KEY_LONG) {
            nav->screen = USAGE_SCREEN_OFF;
            r.screen_changed = true;
        } else {
            nav->page = USAGE_PAGE_OVERVIEW;
        }
        break;
    }
    r.page_changed = nav->page != before;
    return r;
}

usage_nav_result_t usage_nav_tick(usage_nav_t *nav, int64_t now_ms) {
    usage_nav_result_t r = { false, false };
    const int64_t idle = now_ms - nav->last_activity_ms;
    if (nav->screen == USAGE_SCREEN_ON && idle >= USAGE_DIM_AFTER_MS) {
        nav->screen = USAGE_SCREEN_DIM;
        r.screen_changed = true;
    }
    if (nav->screen == USAGE_SCREEN_DIM && idle >= USAGE_OFF_AFTER_MS) {
        nav->screen = USAGE_SCREEN_OFF;
        r.screen_changed = true;
    }
    return r;
}

uint8_t usage_nav_backlight(const usage_nav_t *nav) {
    switch (nav->screen) {
    case USAGE_SCREEN_ON:  return USAGE_BACKLIGHT_ON;
    case USAGE_SCREEN_DIM: return USAGE_BACKLIGHT_DIM;
    default:               return 0;
    }
}

int usage_nav_provider(usage_page_t page) {
    return page == USAGE_PAGE_OVERVIEW ? -1 : (int)page - 1;
}
