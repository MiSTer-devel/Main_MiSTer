#include <string.h>
#include <sys/ioctl.h>

#include "wiimote_input.h"
#include "wiimote_ir.h"
#include "joymapping.h"
#include "file_io.h"
#include "menu.h"
#include "user_io.h"

static wiimote_ir_state wiimote_ir[NUMDEV];

void wiimote_input_reset()
{
	for (int i = 0; i < NUMDEV; i++) wiimote_ir[i].reset();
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

