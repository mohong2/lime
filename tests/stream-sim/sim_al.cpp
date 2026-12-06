#include "AL/al.h"
#include "sim.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace sim {

	Stats stats;

	static const int MAX_BUFFERS = 8192;
	static const int MAX_SOURCES = 256;

	struct SimBuffer {
		bool used;
		int frames;
		int channels;
	};

	struct SimSource {
		bool used;
		bool playing;
		ALenum state;
		double playhead;
		float pitch;
		float gain;
		float x, y, z;
		std::vector<ALuint> queue;
	};

	static std::mutex gLock;
	static std::thread gMixer;
	static bool gRunning = false;
	static double gRate = 44100.0;
	static std::chrono::steady_clock::time_point gStart;
	static int gNextBuffer = 1;
	static int gNextSource = 1;

	static SimBuffer gBuffers[MAX_BUFFERS];
	static SimSource gSources[MAX_SOURCES];

	static double Elapsed () {
		return std::chrono::duration<double> (std::chrono::steady_clock::now () - gStart).count ();
	}


	static void MixerLoop () {
		auto last = std::chrono::steady_clock::now ();

		while (gRunning) {
			std::this_thread::sleep_for (std::chrono::milliseconds (1));

			auto now = std::chrono::steady_clock::now ();
			double dt = std::chrono::duration<double> (now - last).count ();
			last = now;

			std::lock_guard<std::mutex> lock (gLock);

			for (int i = 1; i < MAX_SOURCES; i++) {
				SimSource& s = gSources[i];
				if (!s.used || !s.playing) continue;

				double total = 0.0;
				for (size_t k = 0; k < s.queue.size (); k++) total += gBuffers[s.queue[k]].frames;

				double remaining = total - s.playhead;
				if (remaining < 0.0) remaining = 0.0;

				double advance = dt * gRate * (double)s.pitch;

				if (advance >= remaining) {
					s.playhead = total;
					s.playing = false;
					s.state = AL_STOPPED;
					stats.starvations++;
					double t = Elapsed ();
					if (stats.firstStarvation < 0) stats.firstStarvation = t;
					stats.lastStarvation = t;
				} else {
					s.playhead += advance;
				}
			}
		}
	}


	void Start (double sampleRate) {
		gRate = sampleRate;
		gStart = std::chrono::steady_clock::now ();
		ResetStats ();
		gRunning = true;
		gMixer = std::thread (MixerLoop);
	}


	void Stop () {
		gRunning = false;
		if (gMixer.joinable ()) gMixer.join ();
	}


	void ResetStats () {
		stats = Stats ();
		stats.firstStarvation = -1.0;
		stats.lastStarvation = -1.0;
		stats.minWakeMs = -1.0;
		stats.minQueued = -1;
	}


	double Now () {
		return Elapsed ();
	}

}


// --- OpenAL simulation -------------------------------------------------------


ALenum alGetError (void) {
	return AL_NO_ERROR;
}


void alGenBuffers (ALsizei n, ALuint* buffers) {
	std::lock_guard<std::mutex> lock (sim::gLock);

	for (ALsizei i = 0; i < n; i++) {
		int id = sim::gNextBuffer++;
		if (id >= sim::MAX_BUFFERS) { buffers[i] = 0; continue; }
		sim::gBuffers[id].used = true;
		sim::gBuffers[id].frames = 0;
		sim::gBuffers[id].channels = 2;
		buffers[i] = (ALuint)id;
	}
}


void alDeleteBuffers (ALsizei n, const ALuint* buffers) {
	std::lock_guard<std::mutex> lock (sim::gLock);

	for (ALsizei i = 0; i < n; i++) {
		if (buffers[i] > 0 && buffers[i] < (ALuint)sim::MAX_BUFFERS) sim::gBuffers[buffers[i]].used = false;
	}
}


void alGenSources (ALsizei n, ALuint* sources) {
	std::lock_guard<std::mutex> lock (sim::gLock);

	for (ALsizei i = 0; i < n; i++) {
		int id = sim::gNextSource++;
		if (id >= sim::MAX_SOURCES) { sources[i] = 0; continue; }
		sim::SimSource& s = sim::gSources[id];
		s = sim::SimSource ();
		s.used = true;
		s.playing = false;
		s.state = AL_INITIAL;
		s.playhead = 0.0;
		s.pitch = 1.0f;
		s.gain = 1.0f;
		s.x = s.y = s.z = 0.0f;
		sources[i] = (ALuint)id;
	}
}


void alDeleteSources (ALsizei n, const ALuint* sources) {
	std::lock_guard<std::mutex> lock (sim::gLock);

	for (ALsizei i = 0; i < n; i++) {
		if (sources[i] > 0 && sources[i] < (ALuint)sim::MAX_SOURCES) {
			sim::SimSource& s = sim::gSources[sources[i]];
			s = sim::SimSource ();
			s.used = false;
		}
	}
}


void alSourcePlay (ALuint source) {
	std::lock_guard<std::mutex> lock (sim::gLock);
	if (source == 0 || source >= (ALuint)sim::MAX_SOURCES) return;

	sim::SimSource& s = sim::gSources[source];
	s.playing = true;
	s.state = AL_PLAYING;
}


void alSourcePause (ALuint source) {
	std::lock_guard<std::mutex> lock (sim::gLock);
	if (source == 0 || source >= (ALuint)sim::MAX_SOURCES) return;

	sim::SimSource& s = sim::gSources[source];
	s.playing = false;
	s.state = AL_PAUSED;
}


void alSourceStop (ALuint source) {
	std::lock_guard<std::mutex> lock (sim::gLock);
	if (source == 0 || source >= (ALuint)sim::MAX_SOURCES) return;

	sim::SimSource& s = sim::gSources[source];
	s.playing = false;
	s.state = AL_STOPPED;
	s.playhead = 0.0;
}


void alSourceRewind (ALuint source) {
	alSourceStop (source);
}


void alSourcei (ALuint source, ALenum param, ALint value) {
	std::lock_guard<std::mutex> lock (sim::gLock);
	if (source == 0 || source >= (ALuint)sim::MAX_SOURCES) return;

	sim::SimSource& s = sim::gSources[source];

	if (param == AL_BUFFER && value == 0) {
		// Detaching the buffer drops the whole queue, like the real thing.
		s.queue.clear ();
		s.playhead = 0.0;
	}
}


void alSourcef (ALuint source, ALenum param, ALfloat value) {
	std::lock_guard<std::mutex> lock (sim::gLock);
	if (source == 0 || source >= (ALuint)sim::MAX_SOURCES) return;

	sim::SimSource& s = sim::gSources[source];

	if (param == AL_PITCH) s.pitch = value;
	else if (param == AL_GAIN) s.gain = value;
}


void alSource3f (ALuint source, ALenum param, ALfloat v1, ALfloat v2, ALfloat v3) {
	std::lock_guard<std::mutex> lock (sim::gLock);
	if (source == 0 || source >= (ALuint)sim::MAX_SOURCES) return;

	sim::SimSource& s = sim::gSources[source];

	if (param == AL_POSITION) {
		s.x = v1;
		s.y = v2;
		s.z = v3;
	}
}


void alGetSourcei (ALuint source, ALenum param, ALint* value) {
	std::lock_guard<std::mutex> lock (sim::gLock);

	*value = 0;
	sim::stats.getSourceiCalls++;

	if (param == AL_BUFFERS_PROCESSED) {
		sim::stats.processedQueries++;

		double now = sim::Elapsed ();
		if (sim::stats.lastWake >= 0.0) {
			double delta = (now - sim::stats.lastWake) * 1000.0;
			int bucket = delta < 2.0 ? 0 : delta < 5.0 ? 1 : delta < 10.0 ? 2 : delta < 20.0 ? 3 : delta < 50.0 ? 4 : delta < 100.0 ? 5 : delta < 200.0 ? 6 : 7;
			sim::stats.wakeHistogram[bucket]++;
			if (sim::stats.minWakeMs < 0.0 || delta < sim::stats.minWakeMs) sim::stats.minWakeMs = delta;
			if (delta > sim::stats.maxWakeMs) sim::stats.maxWakeMs = delta;
		}
		sim::stats.lastWake = now;

		if (source > 0 && source < (ALuint)sim::MAX_SOURCES) {
			int depth = (int)sim::gSources[source].queue.size ();
			if (sim::stats.maxQueued < depth) sim::stats.maxQueued = depth;
			if (sim::stats.minQueued < 0 || depth < sim::stats.minQueued) sim::stats.minQueued = depth;
		}
	}

	if (source == 0 || source >= (ALuint)sim::MAX_SOURCES) return;

	sim::SimSource& s = sim::gSources[source];

	switch (param) {

		case AL_SOURCE_STATE:
			*value = (ALint)s.state;
			break;

		case AL_BUFFERS_QUEUED:
			*value = (ALint)s.queue.size ();
			break;

		case AL_BUFFERS_PROCESSED:
		{
			int processed = 0;
			double position = s.playhead;

			for (size_t i = 0; i < s.queue.size (); i++) {
				double length = sim::gBuffers[s.queue[i]].frames;
				if (position >= length) {
					processed++;
					position -= length;
				} else {
					break;
				}
			}

			*value = processed;
			break;
		}

		case AL_SAMPLE_OFFSET:
			*value = (ALint)(s.playhead + 0.5);
			break;

		case AL_BYTE_OFFSET:
			*value = (ALint)(s.playhead * 4.0 + 0.5);
			break;

		default:
			*value = 0;
			break;
	}
}


void alGetSourcef (ALuint source, ALenum param, ALfloat* value) {
	std::lock_guard<std::mutex> lock (sim::gLock);

	*value = 0.0f;
	if (source == 0 || source >= (ALuint)sim::MAX_SOURCES) return;

	sim::SimSource& s = sim::gSources[source];

	if (param == AL_PITCH) *value = s.pitch;
	else if (param == AL_GAIN) *value = s.gain;
}


void alGetSource3f (ALuint source, ALenum param, ALfloat* v1, ALfloat* v2, ALfloat* v3) {
	std::lock_guard<std::mutex> lock (sim::gLock);

	*v1 = *v2 = *v3 = 0.0f;
	if (source == 0 || source >= (ALuint)sim::MAX_SOURCES) return;

	sim::SimSource& s = sim::gSources[source];

	if (param == AL_POSITION) {
		*v1 = s.x;
		*v2 = s.y;
		*v3 = s.z;
	}
}


void alBufferData (ALuint buffer, ALenum format, const ALvoid* data, ALsizei size, ALsizei freq) {
	std::lock_guard<std::mutex> lock (sim::gLock);

	sim::stats.bufferDataCalls++;

	if (buffer == 0 || buffer >= (ALuint)sim::MAX_BUFFERS) return;

	int channels = (format == AL_FORMAT_STEREO16) ? 2 : 1;
	sim::gBuffers[buffer].used = true;
	sim::gBuffers[buffer].channels = channels;
	sim::gBuffers[buffer].frames = size / (channels * 2);
}


void alSourceQueueBuffers (ALuint source, ALsizei n, const ALuint* buffers) {
	std::lock_guard<std::mutex> lock (sim::gLock);

	if (source == 0 || source >= (ALuint)sim::MAX_SOURCES) return;

	sim::stats.queueCalls++;
	sim::stats.queuedBuffers += n;

	sim::SimSource& s = sim::gSources[source];

	for (ALsizei i = 0; i < n; i++) {
		s.queue.push_back (buffers[i]);
	}
}


void alSourceUnqueueBuffers (ALuint source, ALsizei n, ALuint* buffers) {
	std::lock_guard<std::mutex> lock (sim::gLock);

	if (source == 0 || source >= (ALuint)sim::MAX_SOURCES) return;

	sim::stats.unqueueCalls++;
	sim::stats.unqueuedBuffers += n;

	sim::SimSource& s = sim::gSources[source];

	int count = (int)s.queue.size ();
	if (n < count) count = n;

	for (int i = 0; i < count; i++) {
		ALuint buffer = s.queue.front ();
		s.queue.erase (s.queue.begin ());
		buffers[i] = buffer;
		s.playhead -= sim::gBuffers[buffer].frames;
		if (s.playhead < 0.0) s.playhead = 0.0;
	}
}


void alDistanceModel (ALenum model) {
}
