#include "doctest.h"
#include "fujinet/platform/esp32/led_manager.h"

#include <initializer_list>

TEST_CASE("mode blink inverts the LED each tick, then puts its level back")
{
    for (const bool rest : {true, false}) {
        CAPTURE(rest);
        fujinet::platform::esp32::SlowBlink blink;
        CHECK(blink.tick(false, rest) == rest);
        // Ending it in either phase restores the level it started from.
        for (const int ticks : {1, 2, 3}) {
            CAPTURE(ticks);
            bool led = rest;
            for (int i = 0; i < ticks; ++i) {
                const bool before = led;
                led = blink.tick(true, led);
                CHECK(led != before);
            }
            led = blink.tick(false, led);
            CHECK(led == rest);
            CHECK(blink.tick(false, led) == rest);
        }
    }
}

TEST_CASE("transfer blink starts lit, alternates, and is dark once the transfer ends")
{
    fujinet::platform::esp32::TransferBlink blink;
    CHECK_FALSE(blink.tick(false));
    for (const int ticks : {3, 20}) { // ended while lit, and after several periods
        CAPTURE(ticks);
        for (int i = 0; i < ticks; ++i) CHECK(blink.tick(true) == (i / 4 % 2 == 0));
        CHECK_FALSE(blink.tick(false));
    }
}

TEST_CASE("network activity holds the LED briefly and coalesces transfers")
{
    fujinet::platform::esp32::NetworkActivityPulse pulse;
    CHECK_FALSE(pulse.tick(0));
    CHECK(pulse.tick(1));
    CHECK(pulse.tick(1));
    CHECK(pulse.tick(1));
    CHECK(pulse.tick(2)); // another transfer extends the pulse
    CHECK(pulse.tick(2));
    CHECK(pulse.tick(2));
    CHECK(pulse.tick(2));
    CHECK_FALSE(pulse.tick(2));
    CHECK(pulse.tick(3));
}
