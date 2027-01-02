#ifndef WIIMOTE_IR_H
#define WIIMOTE_IR_H

#include <linux/input.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>

struct wiimote_ir_state
{
	// Fixed sensor-bar units keep calibration independent of the distance at
	// which tracking first starts. Keep the existing 16-bit calibration range.
	enum { centre = 32768, scale = 4096, maximum = 65534 };

	int point[4][2];
	int previous[2][2];
	int midpoint_x, midpoint_y;
	int midpoint_separation;
	int gravity_x, gravity_y;
	int gravity_reference[3];
	uint64_t gravity_since, gravity_last;
	unsigned gravity_samples;
	bool gravity_valid;
	bool orientation_resolved;
	bool have_orientation;
	bool have_pair;
	bool calibrated;
	bool active;
	bool dropped;
	bool changed;

	void reset()
	{
		for (int i = 0; i < 4; i++) point[i][0] = point[i][1] = 1023;
		active = dropped = changed = false;
		have_pair = false;
		calibrated = false;
		midpoint_x = 512;
		midpoint_y = 384;
		midpoint_separation = 0;
		gravity_x = gravity_y = 0;
		orientation_resolved = have_orientation = false;
		clear_gravity();
	}

	void clear_gravity()
	{
		gravity_valid = false;
		gravity_since = gravity_last = 0;
		gravity_samples = 0;
	}

	void tracking_lost()
	{
		// Discard pair identity, but retain its orientation as a provisional
		// reference until stable gravity can resolve a returning pair.
		have_pair = false;
		orientation_resolved = false;
		clear_gravity();
	}

	void set_gravity(int x, int y, int z, uint64_t now)
	{
		gravity_valid = false;
		if (x < -512 || x > 512 || y < -512 || y > 512 || z < -512 || z > 512) { clear_gravity(); return; }
		int64_t projected = (int64_t)x * x + (int64_t)z * z;
		int64_t total = projected + (int64_t)y * y;
		// Linux reports approximately 100 accelerometer counts per g. Reject
		// weak/strong acceleration and near-vertical pointing, where gravity
		// has too little projection onto the camera plane to resolve roll.
		if (total < 75 * 75 || total > 125 * 125 || projected * 4 < total) { clear_gravity(); return; }
		// A fast pitch movement can briefly reverse apparent gravity even
		// without rotating the remote upside down. Never lock a returning IR
		// pair to that single sample: require 100 ms of steady, near-1g data.
		bool steady = gravity_samples && now >= gravity_last && now - gravity_last <= 50000 &&
			abs(x - gravity_reference[0]) <= 10 && abs(y - gravity_reference[1]) <= 10 && abs(z - gravity_reference[2]) <= 10;
		if (!steady)
		{
			gravity_since = now;
			gravity_samples = 1;
			gravity_reference[0] = x; gravity_reference[1] = y; gravity_reference[2] = z;
		}
		else if (now > gravity_last && gravity_samples < 4) ++gravity_samples;
		gravity_last = now;
		if (gravity_samples < 4 || now - gravity_since < 100000) return;
		gravity_valid = true;
		// Upright is +Z. In the raw IR camera coordinates the bar direction is
		// (Z,X): positive accelerometer X selects positive IR Y. X mirroring
		// happens after roll correction, so do not invert this reference here.
		gravity_x = z;
		gravity_y = x;
	}

	static bool valid_calibration(const int32_t *cal)
	{
		return cal[0] >= 1 && cal[1] <= maximum && (int64_t)cal[1] - cal[0] >= 2 &&
			cal[2] >= 1 && cal[3] <= maximum && (int64_t)cal[3] - cal[2] >= 2;
	}

	void uncalibrated_axis(int axis, int &value, int &minimum, int &maximum) const
	{
		int camera_max = axis ? 767 : 1023;
		// After undoing roll, the sensor bar is horizontal. Use its full length,
		// not its camera-axis projections, to keep sensitivity stable as it rolls.
		int separation = axis ? 0 : midpoint_separation;
		// In this upright view, the midpoint cannot reach the outer half-bar
		// on X. Map its remaining travel to the full axis, as before calibration.
		// X is mirrored after rounding the midpoint, so its odd-separation
		// bounds round in the opposite direction to Y.
		minimum = axis ? separation / 2 : (separation + 1) / 2;
		maximum = camera_max - (axis ? (separation + 1) / 2 : separation / 2);
		value = axis ? midpoint_y : midpoint_x;
		if (maximum - minimum < 2)
		{
			// An image-spanning pair leaves no meaningful travel on this axis.
			minimum = 0;
			maximum = camera_max;
			value = camera_max / 2;
		}
	}

	bool update(unsigned code, int value)
	{
		if (code < ABS_HAT0X || code > ABS_HAT3Y) return false;
		if (!dropped)
		{
			point[(code - ABS_HAT0X) / 2][(code - ABS_HAT0X) & 1] = value;
			changed = true;
		}
		return true;
	}

	static int distance_squared(const int *a, const int *b)
	{
		int dx = b[0] - a[0], dy = b[1] - a[1];
		return dx * dx + dy * dy;
	}

	static bool visible(const int *p)
	{
		return p[0] >= 0 && p[0] <= 1023 && p[1] >= 0 && p[1] <= 767;
	}

	static int divide_nearest(int64_t numerator, int denominator)
	{
		return (numerator + ((numerator < 0) ? -denominator / 2 : denominator / 2)) / denominator;
	}

	static int limit(int value)
	{
		return value < 1 ? 1 : (value > maximum ? maximum : value);
	}

	// Shared by measured IR and the optional gyro-projected emitter rays.
	bool calculate_position(int &x, int &y)
	{
		int dx = previous[1][0] - previous[0][0];
		int dy = previous[1][1] - previous[0][1];
		int span = dx * dx + dy * dy;
		if (span < 8 * 8) return false;
		// Twice the midpoint's offset from the optical centre (512,384).
		// Projections onto the sensor-bar axes undo roll for both output modes.
		int ox = previous[0][0] + previous[1][0] - 1024;
		int oy = previous[0][1] + previous[1][1] - 768;
		// Undo roll in camera-pixel units for the uncalibrated fallback. Divide
		// by one bar length here, preserving distance-dependent midpoint motion.
		// Rotate around the optical centre, then restore the camera coordinates
		// and original X mirroring. Screen alignment still comes from calibration.
		double separation = sqrt((double)span);
		midpoint_separation = (int)(separation + 0.5);
		midpoint_x = 1023 - (int)floor(512 + (ox * dx + oy * dy) / (2 * separation));
		midpoint_y = (int)floor(384 + (-ox * dy + oy * dx) / (2 * separation));

		// Calibrated coordinates divide by the squared separation, combining
		// roll correction with distance normalisation. Keep the v3 scale intact.
		x = limit(centre - divide_nearest((int64_t)scale * (ox * dx + oy * dy), 2 * span));
		y = limit(centre + divide_nearest((int64_t)scale * (-ox * dy + oy * dx), 2 * span));
		return true;
	}

	bool report(int &x, int &y)
	{
		if (dropped || !changed) return false;
		changed = false;

		int first = -1, second = -1, best_score = 0, span = 0;
		for (int i = 0; i < 4; i++)
		{
			if (!visible(point[i])) continue;
			for (int j = i + 1; j < 4; j++)
			{
				if (!visible(point[j])) continue;
				int separation = distance_squared(point[i], point[j]);
				// Closely spaced blobs may come from the same LED cluster.
				if (separation < 8 * 8) continue;
				int score = 0;
				if (have_pair)
				{
					int direct = distance_squared(previous[0], point[i]) + distance_squared(previous[1], point[j]);
					int swapped = distance_squared(previous[1], point[i]) + distance_squared(previous[0], point[j]);
					score = direct < swapped ? direct : swapped;
				}
				// Initially use the widest pair. Subsequently follow the previous
				// emitters instead of allowing an extra IR source to steal a slot.
				if (first < 0 || (have_pair ? score < best_score : separation > span))
				{
					first = i;
					second = j;
					best_score = score;
					span = separation;
				}
			}
		}
		// Without a usable pair, hold the cursor but discard pair orientation.
		// A returning pair may belong to a Wiimote rotated while out of view.
		if (first < 0)
		{
			tracking_lost();
			return false;
		}
		int dx = point[second][0] - point[first][0];
		int dy = point[second][1] - point[first][1];
		// Slot order does not identify left/right. Use gravity for the first
		// trustworthy orientation, then follow continuous IR roll/slot changes.
		// Until gravity is trustworthy, retain the last orientation; only the
		// first acquisition starts from an upright assumption.
		int direction = (have_pair || have_orientation) ? dx * (previous[1][0] - previous[0][0]) +
			dy * (previous[1][1] - previous[0][1]) : dx;
		if (gravity_valid && !orientation_resolved)
		{
			int64_t alignment = (int64_t)dx * gravity_x + (int64_t)dy * gravity_y;
			int64_t gravity_span = (int64_t)gravity_x * gravity_x + (int64_t)gravity_y * gravity_y;
			// An almost perpendicular reference cannot distinguish the two ends.
			// Leave it unresolved and retry with a fresh reading next report.
			if (alignment * alignment * 4 >= (int64_t)span * gravity_span)
			{
				direction = alignment < 0 ? -1 : 1;
				orientation_resolved = true;
			}
		}
		if (direction < 0 || (!direction && dy < 0))
		{
			int tmp = first;
			first = second;
			second = tmp;
			dx = -dx;
			dy = -dy;
		}
		for (int axis = 0; axis < 2; axis++)
		{
			previous[0][axis] = point[first][axis];
			previous[1][axis] = point[second][axis];
		}
		have_pair = true;
		have_orientation = true;

		return calculate_position(x, y);
	}
};

#endif
