// tests/test_usage_nav.c —— 用量看板页面导航与屏幕亮度状态机的 host 测试。
#include "usage_nav.h"

#include <assert.h>
#include <stdio.h>

static void test_paging(void) {
    usage_nav_t nav;
    usage_nav_init(&nav, 0);
    assert(nav.page == USAGE_PAGE_OVERVIEW && usage_nav_backlight(&nav) == USAGE_BACKLIGHT_ON);

    usage_nav_result_t r = usage_nav_key(&nav, USAGE_KEY_DOWN, USAGE_KEY_CLICK, 10);
    assert(r.page_changed && !r.screen_changed && nav.page == USAGE_PAGE_CLAUDE);
    usage_nav_key(&nav, USAGE_KEY_DOWN, USAGE_KEY_DOUBLE, 20);
    assert(nav.page == USAGE_PAGE_GEMINI);
    usage_nav_key(&nav, USAGE_KEY_DOWN, USAGE_KEY_CLICK, 30);
    assert(nav.page == USAGE_PAGE_OVERVIEW);           // 循环
    usage_nav_key(&nav, USAGE_KEY_UP, USAGE_KEY_CLICK, 40);
    assert(nav.page == USAGE_PAGE_GEMINI);
    r = usage_nav_key(&nav, USAGE_KEY_UP, USAGE_KEY_LONG, 50);
    assert(!r.page_changed && nav.page == USAGE_PAGE_GEMINI);  // 长按 UP/DOWN 不翻页

    r = usage_nav_key(&nav, USAGE_KEY_OK, USAGE_KEY_CLICK, 60);
    assert(r.page_changed && nav.page == USAGE_PAGE_OVERVIEW);
    r = usage_nav_key(&nav, USAGE_KEY_OK, USAGE_KEY_CLICK, 70);
    assert(!r.page_changed);

    assert(usage_nav_provider(USAGE_PAGE_OVERVIEW) == -1);
    assert(usage_nav_provider(USAGE_PAGE_CLAUDE) == 0);
    assert(usage_nav_provider(USAGE_PAGE_GEMINI) == 2);
}

static void test_screen_power(void) {
    usage_nav_t nav;
    usage_nav_init(&nav, 1000);

    usage_nav_result_t r = usage_nav_tick(&nav, 1000 + USAGE_DIM_AFTER_MS - 1);
    assert(!r.screen_changed && nav.screen == USAGE_SCREEN_ON);
    r = usage_nav_tick(&nav, 1000 + USAGE_DIM_AFTER_MS);
    assert(r.screen_changed && nav.screen == USAGE_SCREEN_DIM);
    assert(usage_nav_backlight(&nav) == USAGE_BACKLIGHT_DIM);

    // 暗屏时按键只点亮,不翻页。
    r = usage_nav_key(&nav, USAGE_KEY_DOWN, USAGE_KEY_CLICK, 70000);
    assert(r.screen_changed && !r.page_changed && nav.page == USAGE_PAGE_OVERVIEW);
    assert(nav.screen == USAGE_SCREEN_ON);

    // 一直不操作:先暗后关。
    usage_nav_tick(&nav, 70000 + USAGE_DIM_AFTER_MS);
    assert(nav.screen == USAGE_SCREEN_DIM);
    r = usage_nav_tick(&nav, 70000 + USAGE_OFF_AFTER_MS);
    assert(r.screen_changed && nav.screen == USAGE_SCREEN_OFF);
    assert(usage_nav_backlight(&nav) == 0);
    r = usage_nav_tick(&nav, 70000 + 2 * USAGE_OFF_AFTER_MS);
    assert(!r.screen_changed);

    // OK 长按关屏;再按任意键点亮。
    usage_nav_key(&nav, USAGE_KEY_UP, USAGE_KEY_CLICK, 2000000);
    assert(nav.screen == USAGE_SCREEN_ON);
    r = usage_nav_key(&nav, USAGE_KEY_OK, USAGE_KEY_LONG, 2000010);
    assert(r.screen_changed && nav.screen == USAGE_SCREEN_OFF);
    r = usage_nav_key(&nav, USAGE_KEY_OK, USAGE_KEY_LONG, 2000020);
    assert(r.screen_changed && nav.screen == USAGE_SCREEN_ON);
}

int main(void) {
    test_paging();
    test_screen_power();
    printf("test_usage_nav: PASS\n");
    return 0;
}
