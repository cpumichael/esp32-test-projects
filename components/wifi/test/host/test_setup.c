#include "setup_core.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void check_form(const char *s, bool expected)
{
    credentials_t c;
    assert(credentials_parse(s, strlen(s), &c) == expected);
    if (!expected) assert(!memcmp(&c, &(credentials_t){0}, sizeof(c)));
}

static void forms(void)
{
    credentials_t c;
    const char good[] = "ssid=Test+%26+%2B&password=1234%3D%25%26%2B";
    assert(credentials_parse(good, sizeof(good)-1, &c));
    assert(!strcmp(c.ssid, "Test & +") && !strcmp(c.password, "1234=%&+"));
    check_form("ssid=Test&password=12345678", true);
    check_form("ssid=&password=12345678", false);
    check_form("ssid=Test&password=", false);
    check_form("ssid=Test&password=1234567", false);
    check_form("ssid=Test%00&password=12345678", false);
    check_form("ssid=a&password=12345678%0A", false);
    check_form("ssid=a&password=12345678%ff", false);
    check_form("ssid=a&password=12345678&ssid=b", false);
    check_form("ssid=a&ssid=b&password=12345678", false);
    check_form("ssid=a&password=12345678%", false);
    check_form("ssid=a&password=12345678%AZ", false);
    check_form("ssid=123456789012345678901234567890123&password=12345678", false);
    check_form("password=12345678&ssid=test", false);
    char huge[FORM_MAX + 1] = {0};
    assert(!credentials_parse(huge, sizeof(huge), &c));
    for (size_t i = 0; i < sizeof(good) - 1; i++)
        assert(!credentials_parse(good, i, &c));
}

static void records(void)
{
    uint8_t r[RECORD_BYTES];
    credentials_t c = {0}, loaded;
    memset(c.ssid, 'A', 32);
    memset(c.password, 'b', 64);
    assert(credentials_encode(&c, r));
    assert(r[0] == 1 && r[1] == 32 && r[2] == 64);
    assert(credentials_decode(r, sizeof(r), &loaded));
    assert(!memcmp(&c, &loaded, sizeof(c)));
    for (size_t i = 0; i < sizeof(r); ++i) assert(!credentials_decode(r, i, &loaded));
    r[0] = 2;
    assert(!credentials_decode(r, sizeof(r), &loaded));
    r[0] = 1;
    r[1] = 33;
    assert(!credentials_decode(r, sizeof(r), &loaded));
    r[1] = 32;
    r[2] = 65;
    assert(!credentials_decode(r, sizeof(r), &loaded));
    r[2] = 64;
    r[37] = 0;
    assert(!credentials_decode(r, sizeof(r), &loaded));
    c.password[63] = 'z';
    assert(!credentials_encode(&c, r));
    c.password[63] = 0;
    assert(credentials_encode(&c, r));
    r[98] = 1;
    assert(!credentials_decode(r, sizeof(r), &loaded));
    c.ssid[32] = 'X';
    assert(!credentials_encode(&c, r));
}

static void transitions(void)
{
    assert(setup_action_allowed(NET_RETRY, true, false, WIFI_RECONFIGURE));
    assert(setup_action_allowed(NET_ONLINE, true, false, WIFI_FORGET));
    assert(!setup_action_allowed(NET_WAITING, false, false, WIFI_CANCEL_SETUP));
    assert(!setup_action_allowed(NET_WAITING, true, false, WIFI_FORGET));
    assert(setup_action_allowed(NET_DHCP, true, false, WIFI_CANCEL_SETUP));
    assert(!setup_action_allowed(NET_DHCP, true, true, WIFI_CANCEL_SETUP));
    assert(!setup_action_allowed(NET_SAVING, true, false, WIFI_CANCEL_SETUP));
    const uint8_t a[6] = {1}, b[6] = {2};
    assert(setup_can_save(NET_DHCP, false, 3, 3, 1, 1, a, a));
    assert(!setup_can_save(NET_JOINING, false, 3, 3, 1, 1, a, a));
    assert(!setup_can_save(NET_DHCP, true, 3, 3, 1, 1, a, a));
    assert(!setup_can_save(NET_DHCP, false, 2, 3, 1, 1, a, a));
    assert(!setup_can_save(NET_DHCP, false, 3, 3, 0, 0, a, a));
    assert(!setup_can_save(NET_DHCP, false, 3, 3, 1, 2, a, a));
    assert(!setup_can_save(NET_DHCP, false, 3, 3, 1, 1, a, b));
}

int main(void)
{
    forms();
    records();
    transitions();
    puts("Wi-Fi setup forms, storage format and transition guards passed");
}
