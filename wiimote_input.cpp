#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "wiimote_input.h"
#include "wiimote_ir.h"
#include "wiimote_gyro.h"
#include "joymapping.h"
#include "file_io.h"
#include "menu.h"
#include "user_io.h"

static wiimote_ir_state wiimote_ir[NUMDEV];
static struct
{
	int fd;
	char uniq[32];
} wiimote_accelerometer[NUMDEV];
static int accelerometer_count = 0;

void wiimote_input_reset()
{
	wiimote_gyro_reset();
	for (int i = 0; i < accelerometer_count; i++) close(wiimote_accelerometer[i].fd);
	accelerometer_count = 0;
	for (int i = 0; i < NUMDEV; i++) wiimote_ir[i].reset();
}

void wiimote_input_add_accelerometer(int fd, const char *uniq)
{
	if (!uniq || !uniq[0] || accelerometer_count == NUMDEV)
	{
		close(fd);
		return;
	}
	// An open evdev node enables the driver's accelerometer reports. Keep the
	// descriptor outside the controller poll list and query current axes for
	// IR acquisition and gyro calibration, rather than queued motion samples.
	wiimote_accelerometer[accelerometer_count].fd = fd;
	snprintf(wiimote_accelerometer[accelerometer_count].uniq,
		sizeof(wiimote_accelerometer[accelerometer_count].uniq), "%s", uniq);
	accelerometer_count++;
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
	ir.gravity_valid = false;
	int axes[3];
	// Query the current kernel state, preserving native signs. The IR layer
	// maps Linux (X,Y,Z) to (Z,X); acceleration never enters joystick mapping.
	if (wiimote_input_get_acceleration(input[idx].mac, axes))
		ir.set_gravity(axes[0], axes[1], axes[2]);
}

bool wiimote_input_active(int idx)
{
	return wiimote_ir[idx].active;
}

void wiimote_input_calibration_saved(int idx)
{
	wiimote_ir[idx].calibrated = wiimote_ir_state::valid_calibration(input[idx].guncal);
	wiimote_ir[idx].changed = true;
}

void wiimote_input_load_calibration(int idx, const char *name)
{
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
	input[idx].lightgun = 1;
	wiimote_ir_read(idx);
}

static void wiimote_input_send(int idx, int dev, struct input_event ev,
	wiimote_ir_state &ir, int x, int y, bool measured, wiimote_input_callback callback)
{
	input[dev].lightgun = 1;
	for (int axis = 0; axis < 2; axis++)
	{
		ev.type = EV_ABS;
		ev.code = axis;
		ev.value = axis ? y : x;
		// F10 samples measured, corrected IR only. Gyro predictions must never
		// become screen calibration samples, including in the fallback mode.
		if (measured) menu_lightgun_cb(idx, ev.type, ev.code, ev.value);
		if (user_io_osd_is_visible()) continue;
		struct input_absinfo info = {};
		if (ir.calibrated)
		{
			info.minimum = input[idx].guncal[axis ? 0 : 2];
			info.maximum = input[idx].guncal[axis ? 1 : 3];
		}
		else ir.uncalibrated_axis(axis, ev.value, info.minimum, info.maximum);
		callback(&ev, &info, idx, false);
	}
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
		if (!ir.have_pair) wiimote_gyro_lost(idx);
		return;
	}
	wiimote_gyro_anchor(idx, ir.previous);
	wiimote_input_send(idx, dev, ev, ir, x, y, true, callback);
}

void wiimote_input_poll(wiimote_input_callback callback)
{
	// Refresh visible anchors even for steady IR positions: evdev suppresses
	// identical coordinate events, but the cached pair is still valid.
	for (int i = 0; i < NUMDEV; i++)
	{
		if (wiimote_ir[i].active && wiimote_ir[i].have_pair)
			wiimote_gyro_anchor(i, wiimote_ir[i].previous);
	}
	wiimote_gyro_poll(user_io_osd_is_visible());
	if (user_io_osd_is_visible()) return;
	for (int i = 0; i < NUMDEV; i++)
	{
		if (!wiimote_ir[i].active || wiimote_ir[i].have_pair) continue;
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

