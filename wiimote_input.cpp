#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "wiimote_input.h"
#include "wiimote_ir.h"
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
	// descriptor outside the controller poll list and query current axes when
	// acquiring IR, so queued motion samples cannot supply an obsolete pose.
	wiimote_accelerometer[accelerometer_count].fd = fd;
	snprintf(wiimote_accelerometer[accelerometer_count].uniq,
		sizeof(wiimote_accelerometer[accelerometer_count].uniq), "%s", uniq);
	accelerometer_count++;
}

static void wiimote_input_read_gravity(int idx)
{
	wiimote_ir_state &ir = wiimote_ir[idx];
	ir.gravity_valid = false;
	if (!input[idx].mac[0]) return;
	for (int i = 0; i < accelerometer_count; i++)
	{
		if (strcmp(wiimote_accelerometer[i].uniq, input[idx].mac)) continue;
		struct input_absinfo axes[3];
		for (unsigned axis = 0; axis < 3; axis++)
		{
			if (ioctl(wiimote_accelerometer[i].fd, EVIOCGABS(ABS_RX + axis), &axes[axis]) < 0) return;
		}
		// Query the current kernel state on acquisition, not an old queued
		// sample. Accelerometer events never enter joystick/button mapping.
		// Preserve native axis signs; the IR layer maps Linux (X,Y,Z) to (Z,X).
		ir.set_gravity(axes[0].value, axes[1].value, axes[2].value);
		return;
	}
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
	if (!ir.report(x, y)) return;

	input[dev].lightgun = 1;
	for (int axis = 0; axis < 2; axis++)
	{
		// Expose the resulting position as ordinary ABS_X/ABS_Y input events.
		ev.type = EV_ABS;
		ev.code = axis;
		ev.value = axis ? y : x;
		// F10 always samples corrected coordinates, even before calibration
		// exists. report() returns only valid positions, so tracking loss cannot
		// replace the last calibration sample with a synthetic corner position.
		menu_lightgun_cb(idx, ev.type, ev.code, ev.value);
		// Keep calibration active in the OSD without forwarding aim to the core.
		if (user_io_osd_is_visible()) continue;

		struct input_absinfo info = {};
		if (ir.calibrated)
		{
			// Saved bounds are ordered top, bottom, left, right. These describe
			// corrected coordinates and must only be used with corrected values.
			info.minimum = input[idx].guncal[axis ? 0 : 2];
			info.maximum = input[idx].guncal[axis ? 1 : 3];
		}
		else
		{
			// Without calibration, use the roll-corrected midpoint and map its
			// available upright travel to the full axis.
			ir.uncalibrated_axis(axis, ev.value, info.minimum, info.maximum);
		}

		// The shared input path scales these bounds to the core's 8-bit axes
		// and resolves the IR node to its merged controller/player assignment.
		callback(&ev, &info, idx, false);
	}
}

