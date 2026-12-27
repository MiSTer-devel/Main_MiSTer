#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>

#include "wiimote_gyro.h"
#include "wiimote_input.h"
#include "cfg.h"
#include "joymapping.h"
#include "menu.h"

struct wiimote_gyro_sensor
{
	int fd;
	char uniq[32];
	uint64_t next_sample;
	bool announce;
	wiimote_gyro_state state;
};
static wiimote_gyro_sensor sensors[NUMDEV];
static int sensor_count = 0;

static uint64_t monotonic_us()
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static int sensor_for_node(int idx)
{
	if (!cfg.wiimote_gyro || !input[idx].mac[0]) return -1;
	for (int i = 0; i < sensor_count; i++)
		if (!strcmp(sensors[i].uniq, input[idx].mac))
			return i;
	return -1;
}

void wiimote_gyro_reset()
{
	// The hotplug worker closes descriptors; reset only the borrowed references.
	sensor_count = 0;
}

bool wiimote_gyro_add(int fd, const char *uniq)
{
	if (fd < 0 || !cfg.wiimote_gyro || !uniq || !uniq[0] || sensor_count == NUMDEV) return false;
	auto &sensor = sensors[sensor_count++];
	sensor.fd = fd;
	snprintf(sensor.uniq, sizeof(sensor.uniq), "%s", uniq);
	sensor.next_sample = 0;
	sensor.announce = true;
	sensor.state.reset();
	// Experimental, based on the measured 0330 remote reversing all three
	// axes. This is a test-build assumption, not a universal model profile.
	struct input_id id = {};
	if (!ioctl(fd, EVIOCGID, &id) && id.vendor == 0x057e && id.product == 0x0330)
		sensor.state.axis_direction = -1;
	return true;
}

void wiimote_gyro_anchor(int idx, const int points[2][2])
{
	int i = sensor_for_node(idx);
	if (i >= 0) sensors[i].state.anchor(points, monotonic_us());
}

void wiimote_gyro_lost(int idx)
{
	int i = sensor_for_node(idx);
	if (i >= 0) sensors[i].state.lost();
}

void wiimote_gyro_poll(bool paused)
{
	if (!sensor_count) return;
	uint64_t now = monotonic_us();
	for (int i = 0; i < sensor_count; i++)
	{
		auto &sensor = sensors[i];
		if (paused || !cfg.wiimote_gyro)
		{
			sensor.state.invalidate();
			continue;
		}
		// Show once after discovery, when no menu obscures the notification.
		if (sensor.announce)
		{
			Info("Wii MotionPlus detected\nKeep Wiimote still on a table\nto calibrate the gyro", 5000);
			sensor.announce = false;
		}
		if (now < sensor.next_sample) continue;
		sensor.next_sample = now + 8000;
		int rates[3] = {};
		bool valid = true;
		for (unsigned axis = 0; axis < 3; axis++)
		{
			struct input_absinfo info;
			if (ioctl(sensor.fd, EVIOCGABS(ABS_RX + axis), &info) < 0)
			{
				valid = false;
				break;
			}
			rates[axis] = info.value;
		}
		// Sample current rates continuously with monotonic timestamps. evdev
		// omits identical ABS values, so integrating only changed events would
		// stop both zero-rate calibration and constant-speed rotation.
		bool was_ready = sensor.state.ready;

		if (valid)
		{
			int acceleration[3];
			bool have_acceleration = !was_ready && wiimote_input_get_acceleration(sensor.uniq, acceleration);
			sensor.state.sample(rates, now, have_acceleration ? acceleration : nullptr);
		}
		else sensor.state.invalidate();
		if (!was_ready && sensor.state.ready)
		{
			Info("Wii MotionPlus ready");
		}
	}
}

bool wiimote_gyro_predict(int idx, int points[2][2])
{
	int i = sensor_for_node(idx);
	return i >= 0 && sensors[i].state.predict(monotonic_us(), cfg.wiimote_gyro_timeout, points);
}
