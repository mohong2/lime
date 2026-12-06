#ifndef LIME_TEST_SIM_H
#define LIME_TEST_SIM_H

namespace sim {

	struct Stats {
		long long getSourceiCalls;
		long long processedQueries;
		long long queuedBuffers;
		long long unqueuedBuffers;
		long long queueCalls;
		long long unqueueCalls;
		long long bufferDataCalls;
		long long starvations;
		double firstStarvation;
		double lastStarvation;

		// Wake cadence: interval between consecutive AL_BUFFERS_PROCESSED
		// queries (= one feeder wake), and the queue depth seen there.
		long long wakeHistogram[8];
		double minWakeMs;
		double maxWakeMs;
		double lastWake;
		int minQueued;
		int maxQueued;
	};

	extern Stats stats;

	// Starts the simulated mixer at the given device rate. It consumes queued
	// frames in real time, exactly like an audio device would.
	void Start (double sampleRate);
	void Stop ();

	void ResetStats ();

	// Seconds since Start (), steady clock.
	double Now ();

}

#endif
