#ifndef WIIMOTE_GYRO_H
#define WIIMOTE_GYRO_H

#include <math.h>
#include <stdint.h>
#include <stdlib.h>

// Experimental relative camera rotation. IR fixes position and roll whenever
// visible; the gyro only projects the last two IR rays during a short dropout.
struct wiimote_gyro_state
{
	enum { bias_time_us = 500000, bias_samples = 32, ir_tolerance = 3, sample_gap_us = 50000 };
	uint64_t last_sample, last_ir, quiet_since, bias_start;
	double bias[3], sum[3], low[3], high[3];
	int acceleration_low[3], acceleration_high[3];
	bool window_has_acceleration;
	unsigned samples;
	bool ready, anchored, dirty, visible;
	// Direction relative to the existing native-axis mapping; normal is +1.
	int axis_direction;
	int reference[2][2], quiet_reference[2][2];
	double q[4];

	void reset()
	{
		last_sample = last_ir = quiet_since = bias_start = 0;
		samples = 0;
		window_has_acceleration = false;
		ready = anchored = dirty = visible = false;
		axis_direction = 1;
		for (int i = 0; i < 3; i++) bias[i] = sum[i] = low[i] = high[i] = 0;
		q[0] = 1;
		q[1] = q[2] = q[3] = 0;
	}

	void anchor(const int points[2][2], uint64_t now)
	{
		bool quiet = quiet_since != 0;
		for (int i = 0; i < 2; i++) for (int axis = 0; axis < 2; axis++)
		{
			if (quiet && abs(points[i][axis] - quiet_reference[i][axis]) > ir_tolerance)
			{
				quiet = false;
			}
		}
		if (!quiet || !anchored || !visible)
		{
			// Only observed movement restarts calibration. First acquisition
			// or reacquisition must preserve a stationary no-IR window.
			if (anchored && visible && quiet_since && !quiet)
			{
				bias_start = 0;
				samples = 0;
			}
			quiet_since = now;
			for (int i = 0; i < 2; i++) for (int axis = 0; axis < 2; axis++)
				quiet_reference[i][axis] = points[i][axis];
		}
		for (int i = 0; i < 2; i++) for (int axis = 0; axis < 2; axis++)
			reference[i][axis] = points[i][axis];
		last_ir = now;
		anchored = true;
		visible = true;
		dirty = false;
		q[0] = 1;
		q[1] = q[2] = q[3] = 0;
	}

	void invalidate()
	{
		anchored = dirty = visible = false;
		quiet_since = bias_start = 0;
		samples = 0;
	}

	void lost()
	{
		// Losing sight of the bar affects aim, not a stationary bias window.
		visible = false;
		quiet_since = 0;
	}

	void sample(const int rates[3], uint64_t now, const int *acceleration = nullptr)
	{
		// Linux normalises Motion Plus fast/slow modes to this common scale.
		const double units_per_degree = 8192.0 * 9.0 / 440.0;
		if (last_sample && (now <= last_sample || now - last_sample > sample_gap_us))
		{
			invalidate();
			last_sample = now;
			return;
		}
		uint64_t previous_sample = last_sample;
		last_sample = now;
		for (int i = 0; i < 3; i++) if (rates[i] < -400000 || rates[i] > 400000)
		{
			invalidate();
			return;
		}
		// Learn resting bias independently of aim. A table provides stable
		// acceleration near 1g in any orientation, without a visible IR pair.
		// Fresh steady IR remains a fallback when acceleration is unavailable.
		// Raw gyro magnitude cannot detect motion before its offset is known.
		if (!ready)
		{
			bool fresh_ir = anchored && visible && now >= last_ir && now - last_ir <= sample_gap_us;
			if (!acceleration && !fresh_ir)
			{
				bias_start = 0;
				samples = 0;
				return;
			}
			// Do not mix windows using different sources of stillness evidence.
			if (samples && window_has_acceleration != (acceleration != nullptr))
			{
				bias_start = 0;
				samples = 0;
			}
			window_has_acceleration = acceleration != nullptr;
			if (acceleration)
			{
				double magnitude_squared = 0;
				for (int i = 0; i < 3; i++)
					magnitude_squared += (double)acceleration[i] * acceleration[i];
				// Native acceleration is approximately 100 counts/g. Reject
				// free fall, strong acceleration, and changing gravity direction.
				if (magnitude_squared < 75 * 75 || magnitude_squared > 125 * 125)
				{
					bias_start = 0;
					samples = 0;
					return;
				}
				for (int i = 0; i < 3; i++)
				{
					if (!samples) acceleration_low[i] = acceleration_high[i] = acceleration[i];
					if (acceleration[i] < acceleration_low[i]) acceleration_low[i] = acceleration[i];
					if (acceleration[i] > acceleration_high[i]) acceleration_high[i] = acceleration[i];
					if (acceleration_high[i] - acceleration_low[i] > 10)
					{
						bias_start = 0;
						samples = 0;
						return;
					}
				}
			}
			for (int i = 0; i < 3; i++)
			{
				if (!samples) sum[i] = 0, low[i] = high[i] = rates[i];
				if (rates[i] < low[i]) low[i] = rates[i];
				if (rates[i] > high[i]) high[i] = rates[i];
				if (high[i] - low[i] > units_per_degree)
				{
					bias_start = 0;
					samples = 0;
					return;
				}
				sum[i] += rates[i];
			}
			if (!samples) bias_start = now;
			samples++;
			if (now - bias_start >= bias_time_us && samples >= bias_samples)
			{
				for (int i = 0; i < 3; i++) bias[i] = sum[i] / samples;
				ready = true;
			}
			return;
		}
		// Slowly refresh bias while IR independently confirms a steady pose.
		// This also handles Motion Plus finishing startup after the first samples.
		if (visible && now >= quiet_since && now - quiet_since >= bias_time_us)
		{
			for (int i = 0; i < 3; i++)
				if (fabs(rates[i] - bias[i]) < 30 * units_per_degree)
					bias[i] += 0.02 * (rates[i] - bias[i]);
		}
		if (!anchored || !previous_sample || now <= last_ir) return;
		if (previous_sample < last_ir) previous_sample = last_ir;
		double dt = (now - previous_sample) / 1000000.0;
		const double radians = 0.017453292519943295 / units_per_degree;
		// Native axes: RX=yaw, RY=roll, RZ=pitch. Native yaw has the opposite
		// sign to camera rotation; negate it so horizontal aim agrees with IR.
		double wx = (rates[2] - bias[2]) * radians * axis_direction;
		double wy = (bias[0] - rates[0]) * radians * axis_direction;
		double wz = (rates[1] - bias[1]) * radians * axis_direction;
		double speed = sqrt(wx * wx + wy * wy + wz * wz);
		if (speed < 0.001) return;
		double s = sin(speed * dt / 2) / speed;
		double d[4] = {cos(speed * dt / 2), wx * s, wy * s, wz * s};
		double next[4] = {
			q[0]*d[0] - q[1]*d[1] - q[2]*d[2] - q[3]*d[3],
			q[0]*d[1] + q[1]*d[0] + q[2]*d[3] - q[3]*d[2],
			q[0]*d[2] - q[1]*d[3] + q[2]*d[0] + q[3]*d[1],
			q[0]*d[3] + q[1]*d[2] - q[2]*d[1] + q[3]*d[0]
		};
		double norm = sqrt(next[0]*next[0] + next[1]*next[1] + next[2]*next[2] + next[3]*next[3]);
		for (int i = 0; i < 4; i++) q[i] = next[i] / norm;
		dirty = true;
	}

	bool predict(uint64_t now, unsigned timeout_ms, int points[2][2])
	{
		if (!ready || !anchored || !dirty || now < last_ir || !last_sample ||
			now < last_sample || now - last_sample > sample_gap_us ||
			now - last_ir > (uint64_t)timeout_ms * 1000) return false;
		dirty = false;
		// Approximate camera focal length in raw IR pixels. IR re-anchors every
		// measured frame; this projection is only an experimental short bridge.
		const double focal = 1280;
		for (int i = 0; i < 2; i++)
		{
			double v[3] = {reference[i][0] - 512.0, reference[i][1] - 384.0, focal};
			// Inverse rotation: emitters stay fixed as the camera turns.
			double u[3] = {-q[1], -q[2], -q[3]};
			double t[3] = {2*(u[1]*v[2]-u[2]*v[1]), 2*(u[2]*v[0]-u[0]*v[2]), 2*(u[0]*v[1]-u[1]*v[0])};
			double r[3] = {v[0]+q[0]*t[0]+u[1]*t[2]-u[2]*t[1],
				v[1]+q[0]*t[1]+u[2]*t[0]-u[0]*t[2],
				v[2]+q[0]*t[2]+u[0]*t[1]-u[1]*t[0]};
			if (r[2] < focal / 4) return false;
			double x = 512 + focal * r[0] / r[2], y = 384 + focal * r[1] / r[2];
			if (!isfinite(x) || !isfinite(y) || fabs(x) > 4096 || fabs(y) > 4096) return false;
			points[i][0] = (int)lround(x);
			points[i][1] = (int)lround(y);
		}
		return true;
	}
};

// Runtime glue; descriptors are borrowed from the input hotplug worker.
void wiimote_gyro_reset();
// True means keep fd as an auxiliary sensor; false means it was rejected.
bool wiimote_gyro_add(int fd, const char *uniq);
void wiimote_gyro_anchor(int idx, const int points[2][2]);
void wiimote_gyro_lost(int idx);
void wiimote_gyro_poll(bool paused = false);
bool wiimote_gyro_predict(int idx, int points[2][2]);

#endif
