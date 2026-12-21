#ifndef WIIMOTE_FILTER_H
#define WIIMOTE_FILTER_H

#include <math.h>
#include <stdint.h>

// One Euro filtering in screen fractions, independent of calibration units.
// A shared cutoff preserves the direction of two-dimensional aim movements.
struct wiimote_filter
{
	static constexpr double min_cutoff = 4.0, beta = 40.0, derivative_cutoff = 1.0;
	bool valid = false, settled = true;
	uint64_t time = 0;
	double position[2] = {}, previous[2] = {}, velocity[2] = {};

	void reset()
	{
		valid = false;
		settled = true;
	}

	static double alpha(double cutoff, double dt)
	{
		return 1.0 / (1.0 + 1.0 / (6.283185307179586 * cutoff * dt));
	}

	void update(const double target[2], uint64_t now)
	{
		// First aim and discontinuities must not interpolate from an old pose.
		if (!valid || now < time || now - time > 100000)
		{
			for (int axis = 0; axis < 2; axis++)
			{
				position[axis] = previous[axis] = target[axis];
				velocity[axis] = 0;
			}
			valid = settled = true;
			time = now;
			return;
		}
		// Several queued reports may be handled at the same clock reading.
		// Retain the newest target in the caller and process it on the next tick.
		if (now == time)
		{
			settled = fabs(target[0] - position[0]) < 0.000001 &&
				fabs(target[1] - position[1]) < 0.000001;
			if (settled) for (int axis = 0; axis < 2; axis++) position[axis] = target[axis];
			return;
		}
		double dt = (now - time) / 1000000.0;
		double derivative_alpha = alpha(derivative_cutoff, dt);
		for (int axis = 0; axis < 2; axis++)
		{
			double derivative = (target[axis] - previous[axis]) / dt;
			velocity[axis] += derivative_alpha * (derivative - velocity[axis]);
			previous[axis] = target[axis];
		}
		// 8 Hz at rest; raise the cutoff by 40 Hz per screen/second of motion.
		// Fast movement passes quickly while small resting fluctuations soften.
		double cutoff = min_cutoff + beta * hypot(velocity[0], velocity[1]);
		double gain = alpha(cutoff, dt);
		double error = 0;
		for (int axis = 0; axis < 2; axis++)
		{
			position[axis] += gain * (target[axis] - position[axis]);
			error = fmax(error, fabs(target[axis] - position[axis]));
		}
		time = now;
		// Finish exactly, so evdev's suppression of unchanged reports cannot
		// leave a residual offset or cause endless settling transfers.
		settled = error < 0.000001;
		if (settled) for (int axis = 0; axis < 2; axis++) position[axis] = target[axis];
	}
};

#endif
