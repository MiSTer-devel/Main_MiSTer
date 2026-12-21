#ifndef INPUT_HOTPLUG_H
#define INPUT_HOTPLUG_H

#include <atomic>
#include <assert.h>
#include <pthread.h>
#include <string>
#include <vector>

// The main thread borrows these descriptors only while the worker is idle.
// All descriptor ownership, including slow evdev close/grab calls, stays here.
class InputHotplug
{
public:
	struct Device
	{
		std::string path;
		int fd;
		bool grabbed;
	};

	explicit InputHotplug(const char *directory = "/dev/input");
	~InputHotplug();
	InputHotplug(const InputHotplug &) = delete;
	InputHotplug &operator=(const InputHotplug &) = delete;

	// Call these only while ready(). Force-feedback devices can request a fresh
	// descriptor so their old kernel effects are freed before reconfiguration.
	bool scan(const std::vector<int> &reopen = {});
	// Auxiliary sensors stay open, but are never grabbed as controllers.
	void activate(const std::vector<int> &fds, bool grab, const std::vector<int> &auxiliary = {});
	// Account for the existing synchronous grab/close paths (OSD and Joy-Con).
	void note_grab(int fd, bool grab);
	void forget(int fd);
	bool ready() const { return done.load(std::memory_order_acquire); }
	const std::vector<Device> &devices() const { assert(ready()); return current; }

private:
	enum Job { JOB_NONE, JOB_SCAN, JOB_ACTIVATE, JOB_STOP };
	static void *run(void *arg);
	void rescan();
	void apply();
	void submit(Job next);

	std::string directory;
	std::vector<Device> current;
	std::vector<int> selected;
	std::vector<int> auxiliary;
	std::vector<int> reopen;
	bool grab = false;
	bool started = false;
	std::atomic<bool> done{true};
	pthread_t thread;
	pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
	pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
	Job job = JOB_NONE;
};

#endif
