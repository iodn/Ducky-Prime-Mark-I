#ifndef DUCKYPRIME_APP_H
#define DUCKYPRIME_APP_H

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize the detector and application state, load the payload from
 * microSD and pre-select the first ATTACKMODE. USB is started after this;
 * the payload is read in app_init() so the initial personality can be
 * applied before enumeration. */
void app_init(void);

/* Record the initial button state. Call after platform_usb_init(). The
 * payload was already loaded by app_init(). */
void app_start(void);

/* One iteration of the main loop. Never blocks on USB. */
void app_run(void);

#ifdef __cplusplus
}
#endif

#endif /* DUCKYPRIME_APP_H */
