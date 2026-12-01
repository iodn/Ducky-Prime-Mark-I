#include "app.h"
#include "duckyprime/platform_board.h"
#include "duckyprime/platform_usb.h"

#if defined(DP_DIAG_BLINK) || defined(DP_DIAG_USB_ONLY) || \
    defined(DP_DIAG_STAGES)
static void diag_blink(uint8_t count, uint16_t ms)
{
    uint8_t i;

    for (i = 0u; i < count; i++) {
        platform_led_on(0);
        platform_delay_ms(ms);
        platform_led_off(0);
        platform_delay_ms(ms);
    }
}
#endif

int main(void)
{
    /* Clock, board, LEDs and interrupt controller are platform details. */
    platform_init();

#ifdef DP_DIAG_USB_ONLY
    /* Bring-up diagnostic: three green blinks prove the application started;
     * then start a HID personality with no SD, detector or payload code. */
    diag_blink(3u, 200u);
    platform_usb_set_initial_mode(1u);
    platform_usb_init();
    for (;;) {
    }
#else
#ifdef DP_DIAG_BLINK
    diag_blink(3u, 200u);       /* main started */
#endif
#ifdef DP_DIAG_STAGES
    diag_blink(1u, 300u);       /* platform_init done */
#endif
    /* app_init() reads the payload and pre-selects the first ATTACKMODE's USB
     * configuration before the UDC starts. */
    app_init();
#ifdef DP_DIAG_BLINK
    diag_blink(2u, 100u);       /* app_init done */
#endif
#ifdef DP_DIAG_STAGES
    diag_blink(2u, 300u);       /* app_init done */
#endif
    platform_usb_init();
#ifdef DP_DIAG_BLINK
    diag_blink(1u, 500u);       /* USB init done */
#endif
#ifdef DP_DIAG_STAGES
    diag_blink(3u, 300u);       /* platform_usb_init returned */
#endif
    app_start();

    for (;;) {
        app_run();
    }
#endif

    return 0;
}
