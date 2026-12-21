#ifndef WIIMOTE_INPUT_H
#define WIIMOTE_INPUT_H

#include <linux/input.h>

// Match the shared input callback without exposing input.cpp's private handler.
using wiimote_input_callback = void (*)(struct input_event *, struct input_absinfo *, int, bool);

void wiimote_input_reset();
// Borrows fd from the hotplug worker. True means keep it as an auxiliary sensor;
// false means it was rejected. This module never closes the descriptor.
bool wiimote_input_add_accelerometer(int fd, const char *uniq);
// Read current native acceleration, matched by Bluetooth identity.
bool wiimote_input_get_acceleration(const char *uniq, int axes[3]);
bool wiimote_input_active(int idx);
void wiimote_input_init(int idx);
void wiimote_input_load_calibration(int idx, const char *name);
void wiimote_input_calibration_saved(int idx);

// idx is the IR node; dev is its merged controller/player device.
void wiimote_input_process(int idx, int dev, struct input_event ev, wiimote_input_callback callback);
void wiimote_input_poll(wiimote_input_callback callback);

#endif
