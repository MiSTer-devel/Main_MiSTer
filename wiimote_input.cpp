#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>

#include "wiimote_input.h"
#include "wiimote_ir.h"
#include "wiimote_gyro.h"
#include "wiimote_filter.h"
#include "cfg.h"
#include "joymapping.h"
#include "file_io.h"
#include "menu.h"
#include "user_io.h"

static wiimote_ir_state wiimote_ir[NUMDEV];
static struct
{
	wiimote_filter filter;
	double target[2];
	struct input_absinfo bounds[2];
	uint64_t gravity_poll_time;
} wiimote_aim[NUMDEV];

static uint64_t wiimote_input_time()
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static struct
{
	int fd;
	char uniq[32];
} wiimote_accelerometer[NUMDEV];
static int accelerometer_count = 0;

void wiimote_input_reset()
{
	wiimote_gyro_reset();
	// The hotplug worker owns sensor descriptors; only discard our references.
	accelerometer_count = 0;
	for (int i = 0; i < NUMDEV; i++)
	{
		wiimote_ir[i].reset();
		wiimote_aim[i].filter.reset();
		wiimote_aim[i].gravity_poll_time = 0;
	}
}

bool wiimote_input_add_accelerometer(int fd, const char *uniq)
{
	if (fd < 0 || !uniq || !uniq[0] || accelerometer_count == NUMDEV) return false;
	// An open evdev node enables the driver's accelerometer reports. Keep the
	// borrowed descriptor outside the controller poll list and query axes for
	// IR acquisition and gyro calibration, rather than queued motion samples.
	wiimote_accelerometer[accelerometer_count].fd = fd;
	snprintf(wiimote_accelerometer[accelerometer_count].uniq,
		sizeof(wiimote_accelerometer[accelerometer_count].uniq), "%s", uniq);
	accelerometer_count++;
	return true;
}

bool wiimote_input_get_acceleration(const char *uniq, int axes[3])
{
	if (!uniq || !uniq[0]) return false;
	for (int i = 0; i < accelerometer_count; i++)
	{
		if (strcmp(wiimote_accelerometer[i].uniq, uniq)) continue;
		for (unsigned axis = 0; axis < 3; axis++)
		{
			struct input_absinfo info;
			if (ioctl(wiimote_accelerometer[i].fd, EVIOCGABS(ABS_RX + axis), &info) < 0) return false;
			axes[axis] = info.value;
		}
		return true;
	}
	return false;
}

static void wiimote_input_read_gravity(int idx)
{
	wiimote_ir_state &ir = wiimote_ir[idx];
	wiimote_aim[idx].gravity_poll_time = wiimote_input_time();
	ir.gravity_valid = false;
	int axes[3];
	// Query the current kernel state, preserving native signs. The IR layer
	// maps Linux (X,Y,Z) to (Z,X); acceleration never enters joystick mapping.
	if (wiimote_input_get_acceleration(input[idx].mac, axes))
		ir.set_gravity(axes[0], axes[1], axes[2], wiimote_aim[idx].gravity_poll_time);
	else ir.clear_gravity();
}

bool wiimote_input_active(int idx)
{
	return wiimote_ir[idx].active;
}

void wiimote_input_calibration_saved(int idx)
{
	wiimote_aim[idx].filter.reset();
	wiimote_ir[idx].calibrated = wiimote_ir_state::valid_calibration(input[idx].guncal);
	wiimote_ir[idx].changed = true;
}

void wiimote_input_load_calibration(int idx, const char *name)
{
	wiimote_aim[idx].filter.reset();
	int32_t cal[4];
	wiimote_ir[idx].calibrated = FileLoadConfig(name, cal, sizeof(cal)) == sizeof(cal) &&
		wiimote_ir_state::valid_calibration(cal);
	if (wiimote_ir[idx].calibrated) memcpy(input[idx].guncal, cal, sizeof(cal));
}

static void wiimote_ir_read(int idx)
{
	// evdev omits unchanged axes. Seed all coordinates when opening the node
	// and resynchronise them after a dropped report.
	for (unsigned code = ABS_HAT0X; code <= ABS_HAT3Y; code++)
	{
		struct input_absinfo info;
		int value = 1023;
		if (ioctl(pool[idx].fd, EVIOCGABS(code), &info) >= 0) value = info.value;
		wiimote_ir[idx].update(code, value);
	}
}

void wiimote_input_init(int idx)
{
	struct input_absinfo x, y;
	// Accessories also report hat axes, but with different ranges.
	if (ioctl(pool[idx].fd, EVIOCGABS(ABS_HAT0X), &x) < 0 || x.maximum != 1023 ||
		ioctl(pool[idx].fd, EVIOCGABS(ABS_HAT0Y), &y) < 0 || y.maximum != 767) return;
	wiimote_ir[idx].active = true;
	wiimote_aim[idx].filter.reset();
	wiimote_aim[idx].gravity_poll_time = 0;
	input[idx].lightgun = 1;
	wiimote_ir_read(idx);
}

static void wiimote_input_send_filtered(int idx, struct input_event ev, wiimote_input_callback callback)
{
	auto &aim = wiimote_aim[idx];
	for (int axis = 0; axis < 2; axis++)
	{
		ev.type = EV_ABS;
		ev.code = axis;
		ev.value = aim.bounds[axis].minimum + (int)lround(aim.filter.position[axis] *
			(aim.bounds[axis].maximum - aim.bounds[axis].minimum));
		callback(&ev, &aim.bounds[axis], idx, false);
	}
}

static void wiimote_input_send(int idx, int dev, struct input_event ev,
	wiimote_ir_state &ir, int x, int y, bool measured, wiimote_input_callback callback)
{
	input[dev].lightgun = 1;
	struct input_absinfo bounds[2] = {};
	int values[2] = {x, y};
	for (int axis = 0; axis < 2; axis++)
	{
		ev.type = EV_ABS;
		ev.code = axis;
		ev.value = axis ? y : x;
		// F10 samples measured, corrected IR only. Gyro predictions must never
		// become screen calibration samples, including in the fallback mode.
		if (measured) menu_lightgun_cb(idx, ev.type, ev.code, ev.value);
		struct input_absinfo &info = bounds[axis];
		if (ir.calibrated)
		{
			info.minimum = input[idx].guncal[axis ? 0 : 2];
			info.maximum = input[idx].guncal[axis ? 1 : 3];
		}
		else ir.uncalibrated_axis(axis, ev.value, info.minimum, info.maximum);
		values[axis] = ev.value;
	}
	auto &aim = wiimote_aim[idx];
	if (user_io_osd_is_visible())
	{
		aim.filter.reset();
		return;
	}
	if (!measured || !cfg.wiimote_filter)
	{
		// Gyro prediction bypasses IR smoothing. Disabling the filter also
		// sends mapped measurements directly and discards any filter history.
		aim.filter.reset();
		for (int axis = 0; axis < 2; axis++)
		{
			ev.type = EV_ABS;
			ev.code = axis;
			ev.value = values[axis];
			callback(&ev, &bounds[axis], idx, false);
		}
		return;
	}
	for (int axis = 0; axis < 2; axis++)
	{
		const auto &info = bounds[axis];
		if (info.maximum <= info.minimum)
		{
			aim.filter.reset();
			return;
		}
		// Normalize after fallback/calibration mapping, before the shared input
		// handler reduces precision to eight bits. Clamp as that handler does.
		aim.target[axis] = fmax(0.0, fmin(1.0,
			(double)(values[axis] - info.minimum) / (info.maximum - info.minimum)));
		aim.bounds[axis] = info;
	}
	aim.filter.update(aim.target, wiimote_input_time());
	wiimote_input_send_filtered(idx, ev, callback);
}

void wiimote_input_process(int idx, int dev, struct input_event ev, wiimote_input_callback callback)
{
	int x, y;

	wiimote_ir_state &ir = wiimote_ir[idx];

	if (ev.type == EV_ABS)
	{
		// evdev sends only changed coordinates. Cache them until SYN_REPORT so
		// pair selection and aiming use a complete frame, including unchanged axes.
		ir.update(ev.code, ev.value);
		return;
	}

	if (ev.type != EV_SYN) return;

	if (ev.code == SYN_DROPPED)
	{
		// The evdev queue overflowed. update() ignores subsequent coordinates
		// while dropped is set, since the partial frame cannot be trusted.
		ir.dropped = true;
		ir.tracking_lost();
		wiimote_aim[idx].filter.reset();
		return;
	}

	if (ev.code != SYN_REPORT) return;

	if (ir.dropped)
	{
		// At the next report boundary, rebuild all four points from the kernel
		// instead of combining stale cached axes with incomplete event updates.
		ir.dropped = false;
		wiimote_ir_read(idx);
	}

	// Refresh the gravity reference on acquisition (or until a usable sample
	// arrives). Once resolved, ordinary IR tracking supplies smooth roll.
	if (!ir.orientation_resolved) wiimote_input_read_gravity(idx);

	// Select two emitters and calculate distance/roll-corrected coordinates.
	// No changes or no usable pair means no output: both the core and the
	// calibration screen retain their last valid position until tracking resumes.
	if (!ir.report(x, y))
	{
		if (!ir.have_pair)
		{
			wiimote_aim[idx].filter.reset();
			wiimote_gyro_lost(idx);
		}
		return;
	}
	wiimote_gyro_anchor(idx, ir.previous);
	wiimote_input_send(idx, dev, ev, ir, x, y, true, callback);
}

void wiimote_input_poll(wiimote_input_callback callback)
{
	uint64_t gravity_now = wiimote_input_time();
	// Refresh visible anchors even for steady IR positions: evdev suppresses
	// identical coordinate events, but the cached pair is still valid.
	for (int i = 0; i < NUMDEV; i++)
	{
		auto &ir = wiimote_ir[i];
		// Steady IR may stop producing events. Finish gravity confirmation
		// independently, without consuming a partially received IR frame.
		if (ir.active && ir.have_pair && !ir.orientation_resolved && !ir.changed &&
			gravity_now >= wiimote_aim[i].gravity_poll_time && gravity_now - wiimote_aim[i].gravity_poll_time >= 8000)
		{
			wiimote_input_read_gravity(i);
			if (ir.gravity_valid)
			{
				int old_dx = ir.previous[1][0] - ir.previous[0][0];
				int old_dy = ir.previous[1][1] - ir.previous[0][1];
				ir.changed = true;
				int x, y;
				if (ir.report(x, y) && (old_dx != ir.previous[1][0] - ir.previous[0][0] ||
					old_dy != ir.previous[1][1] - ir.previous[0][1]))
				{
					struct input_event ev = {};
					int dev = input[i].bind >= 0 ? input[i].bind : i;
					// Update the corrected aim, but do not invent an F10 sample.
					wiimote_input_send(i, dev, ev, ir, x, y, false, callback);
				}
			}
		}
		if (!cfg.wiimote_filter || user_io_osd_is_visible() || !wiimote_ir[i].active || !wiimote_ir[i].have_pair)
			wiimote_aim[i].filter.reset();
		if (wiimote_ir[i].active && wiimote_ir[i].have_pair)
			wiimote_gyro_anchor(i, wiimote_ir[i].previous);
	}
	wiimote_gyro_poll(user_io_osd_is_visible());
	if (user_io_osd_is_visible())
	{
		for (int i = 0; i < NUMDEV; i++) wiimote_aim[i].filter.reset();
		return;
	}
	uint64_t now = wiimote_input_time();
	for (int i = 0; i < NUMDEV; i++)
	{
		if (!wiimote_ir[i].active) continue;
		if (wiimote_ir[i].have_pair)
		{
			auto &aim = wiimote_aim[i];
			// evdev can stop sending events as soon as the raw aim stops. Keep
			// settling its last target, but never replay F10 calibration samples.
			if (aim.filter.valid && !aim.filter.settled &&
				(now < aim.filter.time || now - aim.filter.time >= 8000))
			{
				aim.filter.update(aim.target, now);
				struct input_event ev = {};
				wiimote_input_send_filtered(i, ev, callback);
			}
			continue;
		}
		int points[2][2];
		if (!wiimote_gyro_predict(i, points)) continue;
		wiimote_ir_state predicted = wiimote_ir[i];
		memcpy(predicted.previous, points, sizeof(points));
		int x, y;
		if (!predicted.calculate_position(x, y)) continue;
		// An image-spanning virtual bar has no usable fallback horizontal range.
		if (!predicted.calibrated && predicted.midpoint_separation >= 1021) continue;
		int dev = input[i].bind >= 0 ? input[i].bind : i;
		struct input_event ev = {};
		wiimote_input_send(i, dev, ev, predicted, x, y, false, callback);
	}
}

