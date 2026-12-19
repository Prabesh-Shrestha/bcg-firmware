#ifndef BCG_STREAM_H
#define BCG_STREAM_H

#include <stdint.h>

#include "esp_err.h"

/*
 * Sensor sampling and live data stream.
 *
 * Reads the two ADS8866 daisy-chains (64 bits each = 2 sensor boards per
 * port) at BCG_SAMPLE_RATE_HZ and publishes every sample as one text line:
 *
 *     S,<seq>,<t_us>,<chain1 hex64>,<chain2 hex64>\n
 *
 * on
 *   - the USB serial port (only while a computer is reading it), and
 *   - TCP port BCG_STREAM_TCP_PORT to every connected viewer.
 * Every few seconds an info line is sent on both:
 *
 *     I,<device id>,<firmware version>,<ip or ->,<setup|online|offline>\n
 *
 * While on Wi-Fi the device also broadcasts a UDP beacon on
 * BCG_STREAM_BEACON_PORT so the viewer can find it:
 *
 *     BCGBEACON,<device id>,<firmware version>,<ip>,<tcp port>
 *
 * Sampling starts at boot and never depends on the network.
 */

/* Sampling + USB stream. Call first, before any networking. */
esp_err_t bcg_stream_start(void);

/* TCP stream + discovery beacon. Call after bcg_wifi_init() (needs lwIP). */
esp_err_t bcg_stream_start_network(void);

/* Samples taken / dropped because an output could not keep up. */
uint32_t bcg_stream_sample_count(void);
uint32_t bcg_stream_dropped_count(void);

#endif
