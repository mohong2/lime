// Drives lime::StreamSource against a simulated OpenAL device (sim_al.cpp).
//
//   stream-sim <file.mp3> <durationMs> [--old]
//
// The point is not to replace listening tests: it is to prove the feeder
// thread keeps the ring filled, that the reported time tracks the mixer and
// never goes backwards, and that seek / pause / loop / dispose behave. The
// same driver is used to compare this implementation against the 5 ms polling
// version (built with /DSIM_OLD) so the cost of "keep the queue full" can be
// measured instead of guessed.

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "sim.h"
#include "AL/al.h"

#include "../../project/src/media/StreamDecoder.cpp"

#ifdef SIM_OLD
#include "old/StreamSource.old.cpp"
#else
#include "../../project/src/media/StreamSource.cpp"
#endif


static int gFailures = 0;

static void Check (bool ok, const char* what) {
	if (!ok) {
		std::printf ("  FAIL  %s\n", what);
		gFailures++;
	}
}

static void SleepMs (double ms) {
	std::this_thread::sleep_for (std::chrono::microseconds ((long long)(ms * 1000.0)));
}

static const int STATE_PLAYING = 1;
static const int STATE_FINISHED = 3;


// Plays a stream from the beginning to its end and reports how well the
// reported time tracks the mixer.
static void TestPlaythrough (const char* path, double durationMs) {
	std::printf ("\n[playthrough] %s (%.0f ms)\n", path, durationMs);

	double startStarvations = (double)sim::stats.starvations;

	int handle = lime_stream_source_create_file ((value)path);

	if (handle < 0) {
		Check (false, "create_file");
		return;
	}

	double t0 = sim::Now ();
	lime_stream_source_play (handle);

	double offset = -1.0;
	double last = -1.0;
	double maxDrift = 0.0;
	double startLatency = -1.0;
	bool monotonic = true;
	bool finished = false;
	double finishDelay = -1.0;
	double finalTime = 0.0;
	long long bodyStarvations = 0;
	long long starvationBaseline = sim::stats.starvations;

	while (sim::Now () - t0 < durationMs / 1000.0 + 3.0) {

		double now = sim::Now ();
		double wall = (now - t0) * 1000.0;
		double time = lime_stream_source_get_time (handle);
		int state = lime_stream_source_get_state (handle);

		if (startLatency < 0.0 && time > 1.0) startLatency = wall;

		if (state == STATE_PLAYING && time > 300.0 && time < durationMs - 300.0) {

			if (offset < 0.0) offset = wall - time;

			double drift = std::fabs (time - (wall - offset));
			if (drift > maxDrift) maxDrift = drift;

			long long starved = sim::stats.starvations - starvationBaseline;
			if (starved > bodyStarvations) bodyStarvations = starved;

		}

		if (last >= 0.0 && time < last - 2.0) monotonic = false;
		last = time;

		if (state == STATE_FINISHED) {
			finished = true;
			finishDelay = wall - durationMs;
			finalTime = time;
			break;
		}

		SleepMs (4.0);

	}

	lime_stream_source_destroy (handle);

	std::printf ("  startLatency=%.1fms  maxDrift=%.1fms  monotonic=%s  finished=%s  finishDelay=%+.0fms  finalTime=%.0fms  bodyStarvations=%lld\n",
		startLatency, maxDrift, monotonic ? "yes" : "NO", finished ? "yes" : "NO", finishDelay, finalTime, bodyStarvations);

	Check (finished, "stream should report FINISHED");
	Check (monotonic, "reported time must not go backwards");
	Check (bodyStarvations == 0, "the ring must never run dry while playing");
	Check (std::fabs (finalTime - durationMs) < 60.0, "final time should be the file length");
	Check (finishDelay < 300.0, "FINISHED should be reported promptly");
	Check (startLatency < 120.0, "playback should start quickly");

	(void)startStarvations;
}


static void TestSeek (const char* path, double durationMs) {
	std::printf ("\n[seek] %s\n", path);

	int handle = lime_stream_source_create_file ((value)path);
	if (handle < 0) { Check (false, "create_file"); return; }

	lime_stream_source_play (handle);
	SleepMs (1200.0);

	double before = lime_stream_source_get_time (handle);

	double seekAt = sim::Now ();
	lime_stream_source_seek (handle, 5000.0);
	SleepMs (220.0);

	double after = lime_stream_source_get_time (handle);
	double expected = 5000.0 + (sim::Now () - seekAt) * 1000.0;
	double settled = -1.0;
	std::printf ("  before seek=%.0fms  after seek=%.0fms (expected ~%.0fms)\n", before, after, expected);

	if (std::fabs (after - expected) < 150.0) settled = after;

	double previous = after;
	bool monotonic = true;
	bool advanced = false;
	double peak = after;
	long long starvationBaseline = sim::stats.starvations;

	for (int i = 0; i < 100; i++) {
		SleepMs (10.0);
		double time = lime_stream_source_get_time (handle);
		if (time < previous - 2.0) monotonic = false;
		if (time > previous + 10.0) advanced = true;
		if (time > peak) peak = time;
		previous = time;
	}

	Check (before > 900.0 && before < 1800.0, "time before the seek should be ~1.2 s");
	Check (settled > 0.0, "time should jump to the seek target");
	Check (monotonic, "time must stay monotonic after a seek");
	Check (advanced, "playback must resume after a seek");
	Check (peak > 5500.0, "playback must keep advancing after a seek");
	Check (sim::stats.starvations == starvationBaseline, "seek must not leave the source starved");

	lime_stream_source_destroy (handle);
	(void)durationMs;
}


static void TestPauseResume (const char* path) {
	std::printf ("\n[pause/resume] %s\n", path);

	int handle = lime_stream_source_create_file ((value)path);
	if (handle < 0) { Check (false, "create_file"); return; }

	lime_stream_source_play (handle);
	SleepMs (800.0);

	double a = lime_stream_source_get_time (handle);
	lime_stream_source_pause (handle);
	SleepMs (400.0);
	double b = lime_stream_source_get_time (handle);

	lime_stream_source_play (handle);
	SleepMs (400.0);
	double c = lime_stream_source_get_time (handle);

	std::printf ("  playing=%.0fms  paused=%.0fms  resumed=%.0fms\n", a, b, c);

	Check (std::fabs (a - b) < 5.0, "time must freeze while paused");
	Check (c > b + 200.0, "time must advance again after resume");

	lime_stream_source_destroy (handle);
}


static void TestLoop (const char* path, double durationMs) {
	std::printf ("\n[loop] %s\n", path);

	int handle = lime_stream_source_create_file ((value)path);
	if (handle < 0) { Check (false, "create_file"); return; }

	lime_stream_source_set_loops (handle, 1);
	lime_stream_source_play (handle);

	// Jump close to the end so the wrap happens within a couple of seconds.
	double tail = durationMs - 1500.0;
	lime_stream_source_seek (handle, tail);

	bool wrapped = false;
	bool finished = false;
	double previous = -1.0;
	double afterWrap = -1.0;
	double t0 = sim::Now ();

	while (sim::Now () - t0 < durationMs / 1000.0 + 6.0) {

		double time = lime_stream_source_get_time (handle);
		int state = lime_stream_source_get_state (handle);

		if (previous >= 0.0 && time < previous - 500.0) wrapped = true;
		if (wrapped && afterWrap < 0.0 && time > 0.0) afterWrap = time;
		previous = time;

		if (state == STATE_FINISHED) { finished = true; break; }

		SleepMs (10.0);
	}

	std::printf ("  wrapped=%s  afterWrap=%.0fms  finished=%s\n", wrapped ? "yes" : "NO", afterWrap, finished ? "yes" : "NO");

	Check (wrapped, "a looping stream must wrap back to the start");
	Check (finished, "a single loop must still report FINISHED");

	lime_stream_source_destroy (handle);
}


static void TestDisposeWhilePlaying (const char* path) {
	std::printf ("\n[dispose] %s\n", path);

	int handle = lime_stream_source_create_file ((value)path);
	if (handle < 0) { Check (false, "create_file"); return; }

	lime_stream_source_play (handle);
	SleepMs (400.0);

	double t0 = sim::Now ();
	lime_stream_source_destroy (handle);
	double elapsed = (sim::Now () - t0) * 1000.0;

	std::printf ("  destroy took %.1fms\n", elapsed);

	Check (elapsed < 50.0, "dispose must not block on the decoder");
}


static long long gWakeBase = 0;

static void TestSegment (const char* name) {
	long long now = sim::stats.processedQueries;
	std::printf ("[segment] %-18s wakes=%lld\n", name, now - gWakeBase);
	gWakeBase = now;
}


int main (int argc, char** argv) {

	if (argc < 3) {
		std::printf ("usage: %s <file.mp3> <durationMs>\n", argv[0]);
		return 2;
	}

	const char* path = argv[1];
	double durationMs = std::atof (argv[2]);

	sim::Start (44100.0);

	gWakeBase = sim::stats.processedQueries;

	TestPlaythrough (path, durationMs);
	TestSegment ("playthrough");
	TestSeek (path, durationMs);
	TestSegment ("seek");
	TestPauseResume (path);
	TestSegment ("pause");
	TestLoop (path, durationMs);
	TestSegment ("loop");
	TestDisposeWhilePlaying (path);
	TestSegment ("dispose");

	sim::Stop ();

	double seconds = sim::stats.lastStarvation > 0 ? sim::stats.lastStarvation : 1.0;
	long long wakes = sim::stats.processedQueries;
	long long calls = sim::stats.getSourceiCalls + sim::stats.queueCalls + sim::stats.unqueueCalls + sim::stats.bufferDataCalls;

	std::printf ("\n[cost]  wakeups=%lld  ALcalls=%lld  decodedBlocks=%lld  starvations=%lld\n",
		wakes, calls, sim::stats.bufferDataCalls, sim::stats.starvations);

	std::printf ("[wake]  interval min=%.1fms max=%.1fms  <2ms=%lld <5ms=%lld <10ms=%lld <20ms=%lld <50ms=%lld <100ms=%lld <200ms=%lld >=200ms=%lld\n",
		sim::stats.minWakeMs, sim::stats.maxWakeMs,
		sim::stats.wakeHistogram[0], sim::stats.wakeHistogram[1], sim::stats.wakeHistogram[2],
		sim::stats.wakeHistogram[3], sim::stats.wakeHistogram[4], sim::stats.wakeHistogram[5],
		sim::stats.wakeHistogram[6], sim::stats.wakeHistogram[7]);

	std::printf ("[queue] depth min=%d max=%d\n", sim::stats.minQueued, sim::stats.maxQueued);

	std::printf ("\n%s (%d failure%s)\n", gFailures == 0 ? "PASS" : "FAIL", gFailures, gFailures == 1 ? "" : "s");

	return gFailures == 0 ? 0 : 1;
}
