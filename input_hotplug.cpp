#include "input_hotplug.h"

#include <algorithm>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

InputHotplug::InputHotplug(const char *directory) : directory(directory) {}

InputHotplug::~InputHotplug()
{
	if (started)
	{
		submit(JOB_STOP);
		pthread_join(thread, nullptr);
	}
	pthread_cond_destroy(&wake);
	pthread_mutex_destroy(&mutex);
}

void InputHotplug::submit(Job next)
{
	pthread_mutex_lock(&mutex);
	done.store(false, std::memory_order_release);
	job = next;
	pthread_cond_signal(&wake);
	pthread_mutex_unlock(&mutex);
}

bool InputHotplug::scan(const std::vector<int> &next_reopen)
{
	assert(ready());
	if (!started)
	{
		int error = pthread_create(&thread, nullptr, run, this);
		if (error)
		{
			printf("Input hotplug worker: %s\n", strerror(error));
			return false;
		}
		started = true;
	}
	reopen = next_reopen;
	submit(JOB_SCAN);
	return true;
}

void InputHotplug::activate(const std::vector<int> &fds, bool next_grab, const std::vector<int> &next_auxiliary)
{
	assert(ready());
	selected = fds;
	auxiliary = next_auxiliary;
	grab = next_grab;
	submit(JOB_ACTIVATE);
}

void InputHotplug::note_grab(int fd, bool grab)
{
	assert(ready());
	for (auto &device : current) if (device.fd == fd) device.grabbed = grab;
}

void InputHotplug::forget(int fd)
{
	assert(ready());
	current.erase(std::remove_if(current.begin(), current.end(),
		[=](const Device &device) { return device.fd == fd; }), current.end());
}

void *InputHotplug::run(void *arg)
{
	auto *self = static_cast<InputHotplug *>(arg);
	// Like the offload worker, keep work off the main loop's CPU when possible.
	cpu_set_t cpus;
	CPU_ZERO(&cpus);
	CPU_SET(0, &cpus);
	pthread_setaffinity_np(pthread_self(), sizeof(cpus), &cpus);

	for (;;)
	{
		pthread_mutex_lock(&self->mutex);
		while (self->job == JOB_NONE) pthread_cond_wait(&self->wake, &self->mutex);
		Job job = self->job;
		self->job = JOB_NONE;
		pthread_mutex_unlock(&self->mutex);

		if (job == JOB_STOP)
		{
			for (const auto &device : self->current) close(device.fd);
			break;
		}
		if (job == JOB_SCAN) self->rescan();
		else self->apply();
		// Do not use the main thread's profiling ring from this worker.
		self->done.store(true, std::memory_order_release);
	}
	return nullptr;
}

void InputHotplug::rescan()
{
	DIR *dir = opendir(directory.c_str());
	if (!dir) return; // A transient failure must not discard live devices.

	std::vector<Device> next;
	while (auto *entry = readdir(dir))
	{
		if (strncmp(entry->d_name, "event", 5) && strncmp(entry->d_name, "mouse", 5)) continue;
		std::string path = directory + "/" + entry->d_name;
		struct stat node;
		if (stat(path.c_str(), &node)) continue;
		auto previous = std::find_if(current.begin(), current.end(), [&](const Device &device) {
			struct stat opened;
			return device.path == path && std::find(reopen.begin(), reopen.end(), device.fd) == reopen.end()
				&& !fstat(device.fd, &opened)
				&& opened.st_dev == node.st_dev && opened.st_ino == node.st_ino
				&& opened.st_rdev == node.st_rdev;
		});
		if (previous != current.end())
		{
			next.push_back(*previous);
			current.erase(previous);
		}
		else
		{
			int fd = open(path.c_str(), O_RDWR | O_CLOEXEC);
			if (fd >= 0) next.push_back({path, fd, false});
		}
	}
	closedir(dir);
	// close() releases any grab as well. These kernel waits never run on main.
	for (const auto &device : current) close(device.fd);
	current = std::move(next);
}

void InputHotplug::apply()
{
	for (auto device = current.begin(); device != current.end();)
	{
		bool controller = std::find(selected.begin(), selected.end(), device->fd) != selected.end();
		bool sensor = std::find(auxiliary.begin(), auxiliary.end(), device->fd) != auxiliary.end();
		if (!controller && !sensor)
		{
			close(device->fd);
			device = current.erase(device);
		}
		else
		{
			bool next_grab = controller && grab;
			if (device->grabbed != next_grab && !ioctl(device->fd, EVIOCGRAB, next_grab ? 1 : 0))
				device->grabbed = next_grab;
			++device;
		}
	}
}
