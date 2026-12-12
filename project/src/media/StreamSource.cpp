#include <media/StreamDecoder.h>

#include <system/CFFI.h>

#include <AL/al.h>
#include <AL/alc.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>


#ifdef _WIN32

	#ifndef WIN32_LEAN_AND_MEAN
		#define WIN32_LEAN_AND_MEAN
	#endif
	#ifndef NOMINMAX
		#define NOMINMAX
	#endif
	#include <windows.h>

#elif defined (__linux__) || defined (__ANDROID__)

	#include <sys/resource.h>

#endif

#if defined (__APPLE__) && defined (__has_include)
	#if __has_include (<pthread/qos.h>)
		#include <pthread/qos.h>
		#define LIME_STREAM_HAS_QOS 1
	#endif
#endif


#ifndef LIME_HASHLINK
#ifndef __EMSCRIPTEN__


namespace lime {


	// 4096 frames is ~93 ms at 44.1 kHz. Thirty-two blocks give roughly
	// 2.9 seconds of slack (~512 KiB) per stream, which survives a long GC
	// pause or a level load without a dropout; the small block keeps every
	// decode burst short so the feeder never holds a core for long.
	static const int STREAM_BLOCK_FRAMES = 4096;
	static const int STREAM_RING_BUFFERS = 32;
	static const int STREAM_PREBUFFER_BLOCKS = 2;

	// At most this many blocks are decoded per wake. A wake is therefore a few
	// milliseconds of work at worst, and filling the ring after a seek is
	// spread over several short sleeps instead of one long burst.
	static const int STREAM_MAX_FILL_PER_WAKE = 4;

	// Upper bound for the sleep between two refills. Without it a stopped or
	// paused source would leave the feeder asleep across a state change.
	static const double STREAM_MAX_SLEEP_MS = 250.0;

	// After EOF the feeder only waits for the ring to drain, so it may sleep
	// for the whole remaining tail (capped so a stalled device is still
	// noticed within a second).
	static const double STREAM_EOF_SLEEP_MS = 1000.0;


	enum StreamState {

		STREAM_STATE_STOPPED = 0,
		STREAM_STATE_PLAYING = 1,
		STREAM_STATE_PAUSED = 2,
		STREAM_STATE_FINISHED = 3

	};


	enum CommandType {

		CMD_PLAY,
		CMD_PAUSE,
		CMD_STOP,
		CMD_SEEK,
		CMD_SET_LOOPS,
		CMD_DESTROY

	};


	struct Command {

		CommandType type;
		int64_t frame;
		int loops;
		// Lets a burst of seeks report the newest target: only the command
		// matching the latest serial is allowed to clear seekInFlight.
		int serial;

		Command (CommandType type, int64_t frame = 0, int loops = 0, int serial = 0)
			: type (type), frame (frame), loops (loops), serial (serial) {}

	};


	struct BlockInfo {

		int64_t startFrame;
		int frames;

	};


	static int ALGetInt (ALuint source, ALenum param) {

		ALint value = 0;
		alGetSourcei (source, param, &value);
		return (int)value;

	}


	// Playback commands and queue refills need normal scheduling priority.
	// Background priority can delay pause, startup and teardown under CPU load.
	static void SetFeederThreadPriority () {

		#ifdef _WIN32

			SetThreadPriority (GetCurrentThread (), THREAD_PRIORITY_NORMAL);

		#elif defined (__linux__) || defined (__ANDROID__)

			// On Linux nicing the calling thread only affects that thread.
			setpriority (PRIO_PROCESS, 0, 0);

		#elif defined (LIME_STREAM_HAS_QOS)

			pthread_set_qos_class_self_np (QOS_CLASS_USER_INITIATED, 0);

		#endif

	}


	class StreamSource {

		public:

			StreamSource () {

				alSource = 0;
				decoder = NULL;
				valueRoot = NULL;
				channels = 0;
				frameBytes = 0;
				format = 0;
				sampleRate = 0;
				totalSamples = 0;
				threadStarted = false;
				destroyed.store (false);
				exiting.store (false);
				desiredPlaying = false;
				eof = false;
				loopsLeft = 0;
				configuredLoops = 0;
				queuedFrames = 0;
				nextWakeValid = false;
				state.store (STREAM_STATE_STOPPED);
				seekInFlight.store (false);
				seekTargetMs.store (0);
				seekSerial.store (0);
				lastPlayedFrame.store (0);
				lastReportedFrame.store (-1);
				pitchValue.store (1.0f);
				reschedule.store (false);
				statWakes = 0;
				statBlocks = 0;
				statUnderruns = 0;
				queueSeqValue = 0;
				queueSeq.store (0);
				snapFrontFrame.store (-1);
				snapQueuedBlocks.store (0);
				snapLastPlayedFrame.store (0);

				for (int i = 0; i < STREAM_RING_BUFFERS; i++) alBuffers[i] = 0;

			}


			~StreamSource () {}


			bool Initialize (StreamDecoder* decoder) {
				this->decoder = decoder;
				channels = decoder->channels;
				sampleRate = decoder->sampleRate;
				totalSamples = decoder->totalSamples;
				frameBytes = channels * 2;
				format = (channels == 1) ? AL_FORMAT_MONO16 : AL_FORMAT_STEREO16;

				if (sampleRate <= 0) {

					// Nothing can be scheduled without a rate; hand the decoder
					// back so the caller does not have to know that.
					this->decoder->Close ();
					delete this->decoder;
					this->decoder = NULL;
					return false;

				}

				// Clear any stale error left by unrelated audio work.
				while (alGetError () != AL_NO_ERROR) {}

				alGenBuffers (STREAM_RING_BUFFERS, alBuffers);

				if (alGetError () != AL_NO_ERROR) { return false; }

				alGenSources (1, &alSource);

				if (alGetError () != AL_NO_ERROR) { alDeleteBuffers (STREAM_RING_BUFFERS, alBuffers);
					for (int i = 0; i < STREAM_RING_BUFFERS; i++) alBuffers[i] = 0;
					return false;

				}

				for (int i = 0; i < STREAM_RING_BUFFERS; i++) freeBuffers.push_back (alBuffers[i]);

				blockData.resize ((size_t)STREAM_BLOCK_FRAMES * frameBytes);

				try {

					thread = std::thread (&StreamSource::ThreadLoop, this);
					threadStarted = true;
				} catch (...) {

					alDeleteSources (1, &alSource);
					alDeleteBuffers (STREAM_RING_BUFFERS, alBuffers);
					alSource = 0;
					for (int i = 0; i < STREAM_RING_BUFFERS; i++) alBuffers[i] = 0;
					return false;

				}

				return true;

			}


			void Destroy () {

				destroyed.store (true);

				{

					std::lock_guard<std::mutex> lock (commandMutex);
					exiting.store (true);

				}

				commandCv.notify_all ();

				if (threadStarted && thread.joinable ()) {

					thread.join ();
					threadStarted = false;

				}

				if (alSource) {

					alSourceStop (alSource);
					alSourcei (alSource, AL_BUFFER, 0);
					alDeleteSources (1, &alSource);
					alSource = 0;

				}

				if (alBuffers[0]) {

					alDeleteBuffers (STREAM_RING_BUFFERS, alBuffers);

					for (int i = 0; i < STREAM_RING_BUFFERS; i++) alBuffers[i] = 0;

				}

				if (decoder) {

					decoder->Close ();
					delete decoder;
					decoder = NULL;

				}

				if (valueRoot) {

					free_root (valueRoot);
					valueRoot = NULL;

				}

				// Off by default: one line per stream, printed when the stream
				// is released. It answers the only question a field report can
				// answer cheaply - did the ring ever run dry? - on platforms
				// where attaching a profiler is not an option.
				const char* trace = std::getenv ("SEIUN_STREAM_TRACE");

				if (trace && trace[0] != '\0' && statWakes > 0) {

					double seconds = (double)lastPlayedFrame.load () / (double)(sampleRate > 0 ? sampleRate : 1);

					fprintf (stderr, "[stream] %.1fs  blocks=%lld  wakes=%lld (%.1f/s)  underruns=%lld\n",
						seconds, (long long)statBlocks, (long long)statWakes,
						seconds > 0.0 ? (double)statWakes / seconds : 0.0,
						(long long)statUnderruns);

				}

			}


			void Play () {

				Push (Command (CMD_PLAY));

			}


			void Pause () {

				// Stop the mixer immediately, even if the decoder is busy.
				if (alSource) alSourcePause (alSource);
				Push (Command (CMD_PAUSE));

			}


			void Stop () {

				Push (Command (CMD_STOP));

			}


			void Seek (double fileMs) {

				if (sampleRate <= 0) return;

				double clamped = fileMs;
				if (clamped < 0) clamped = 0;

				int64_t frame = (int64_t)((clamped / 1000.0) * (double)sampleRate);

				if (frame > totalSamples) frame = totalSamples;

				seekTargetMs.store ((double)frame * 1000.0 / (double)sampleRate);
				seekInFlight.store (true);

				Push (Command (CMD_SEEK, frame, 0, ++seekSerial));

			}


			void SetLoops (int loops) {

				Push (Command (CMD_SET_LOOPS, 0, loops));

			}


			void SetPitch (float value) {

				if (!(value > 0.01f)) value = 0.01f;

				pitchValue.store (value);

				if (alSource) alSourcef (alSource, AL_PITCH, value);

				// The feeder sizes its next sleep from the playback rate; nudge
				// it so a speed change does not wait out the old deadline.
				reschedule.store (true);
				commandCv.notify_all ();

			}


			float GetPitch () {

				return pitchValue.load ();

			}


			void SetGain (float value) {

				if (alSource) alSourcef (alSource, AL_GAIN, value);

			}


			float GetGain () {

				float value = 1.0f;
				if (alSource) alGetSourcef (alSource, AL_GAIN, &value);
				return value;

			}


			void SetPosition (float x, float y, float z) {

				if (!alSource) return;
				alDistanceModel (AL_NONE);
				alSource3f (alSource, AL_POSITION, x, y, z);

			}


			void GetPosition (float* x, float* y, float* z) {

				if (alSource) {

					alGetSource3f (alSource, AL_POSITION, x, y, z);

				} else {

					*x = 0;
					*y = 0;
					*z = 0;

				}

			}


			int GetState () {

				if (destroyed.load ()) return STREAM_STATE_STOPPED;
				if (seekInFlight.load ()) return STREAM_STATE_PAUSED;
				return state.load ();

			}


			double GetTimeMs () {

				if (destroyed.load ()) return 0;
				if (sampleRate <= 0) return 0;

				if (seekInFlight.load ()) return seekTargetMs.load ();

				if (state.load () == STREAM_STATE_FINISHED) {

					return (double)totalSamples * 1000.0 / (double)sampleRate;

				}

				int64_t sample = 0;
				bool resolved = false;

				// AL_SAMPLE_OFFSET is measured from the oldest buffer still in
				// the queue, so it is only meaningful together with the queue
				// front it was measured against. The feeder publishes that
				// front under a sequence counter: if it retired a block between
				// our two reads the sum would be one block short, so retry
				// instead. Nothing here takes a lock, which keeps a frame from
				// ever waiting on the decoder (or the other way round).
				for (int attempt = 0; attempt < 4; attempt++) {

					uint32_t seq1 = queueSeq.load (std::memory_order_acquire);

					if (seq1 & 1u) {

						std::this_thread::yield ();
						continue;

					}

					int blocks = snapQueuedBlocks.load (std::memory_order_relaxed);
					int64_t front = snapFrontFrame.load (std::memory_order_relaxed);
					int64_t played = snapLastPlayedFrame.load (std::memory_order_relaxed);
					int offset = 0;

					if (blocks > 0 && alSource) {

						offset = ALGetInt (alSource, AL_SAMPLE_OFFSET);
						if (offset < 0) offset = 0;

					}

					if (queueSeq.load (std::memory_order_acquire) != seq1) {

						std::this_thread::yield ();
						continue;

					}

					sample = (blocks > 0) ? (front + (int64_t)offset) : played;
					resolved = true;
					break;

				}

				if (!resolved) {

					// Extremely unlikely (four spins against a feeder that was
					// mid-queue-call every time). Report the last position
					// instead of the last retired block: that one can be a
					// whole ring behind and would throw the chart backwards.
					int64_t previous = lastReportedFrame.load (std::memory_order_relaxed);

					sample = (previous >= 0) ? previous : lastPlayedFrame.load (std::memory_order_relaxed);

				}

				if (sample < 0) sample = 0;
				if (sample > totalSamples) sample = totalSamples;

				// The mixer refreshes the offset once per period, and a stale
				// read or a draining queue can move it back. Never report a
				// smaller position unless the stream really jumped (seek, or a
				// loop wrap), or the chart stutters on the way back.
				int64_t reported = lastReportedFrame.load (std::memory_order_relaxed);

				if (reported >= 0 && sample < reported && reported - sample <= STREAM_BLOCK_FRAMES) {

					sample = reported;

				} else {

					lastReportedFrame.store (sample, std::memory_order_relaxed);

				}

				return (double)sample * 1000.0 / (double)sampleRate;

			}


			// Set by the creation helper before Initialize(). Kept alive for the
			// decoder when the stream reads an in-memory OGG/MP3 image.
			value* valueRoot;


		private:

			void Push (Command command) {

				{

					std::lock_guard<std::mutex> lock (commandMutex);

					if (exiting.load ()) return;

					commands.push_back (command);

				}

				commandCv.notify_one ();

			}


			void ThreadLoop () {
				SetFeederThreadPriority ();

				for (;;) {

					{

						std::unique_lock<std::mutex> lock (commandMutex);

						for (;;) {

							if (exiting.load ()) break;
							if (!commands.empty ()) break;

							if (reschedule.exchange (false)) ScheduleNextWake ();

							if (!desiredPlaying || state.load () == STREAM_STATE_FINISHED || !nextWakeValid) {

								// Nothing is consuming the queue: sleep until a
								// command arrives instead of polling.
								commandCv.wait (lock);
								continue;

							}

							if (commandCv.wait_until (lock, nextWake) == std::cv_status::timeout) break;

						}

						if (exiting.load () && commands.empty ()) break;

						pendingCommands.swap (commands);

					}

					bool destroy = false;

					for (size_t i = 0; i < pendingCommands.size (); i++) {

						if (Apply (pendingCommands[i])) {

							destroy = true;
							break;

						}

					}

					pendingCommands.clear ();

					if (destroy || exiting.load ()) break;

					if (desiredPlaying && state.load () != STREAM_STATE_FINISHED) Pump ();

					ScheduleNextWake ();

				}
			}


			// Returns true for CMD_DESTROY.
			bool Apply (Command command) {

				switch (command.type) {

					case CMD_PLAY:
					{

						desiredPlaying = true;

						if (state.load () == STREAM_STATE_FINISHED) {

							ResetToFrame (0);

						}

						FillBlocks (STREAM_PREBUFFER_BLOCKS);

						if (!queueInfo.empty ()) {

							if (ALGetInt (alSource, AL_SOURCE_STATE) != AL_PLAYING) {

								alSourcePlay (alSource);

							}

							state.store (STREAM_STATE_PLAYING);

						} else if (eof) {

							state.store (STREAM_STATE_FINISHED);
							lastPlayedFrame.store (totalSamples);

						}

						break;

					}

					case CMD_PAUSE:
					{

						desiredPlaying = false;

						if (alSource && ALGetInt (alSource, AL_SOURCE_STATE) == AL_PLAYING) {

							alSourcePause (alSource);

						}

						if (state.load () != STREAM_STATE_FINISHED) {

							state.store (STREAM_STATE_PAUSED);

						}

						break;

					}

					case CMD_STOP:
					{

						desiredPlaying = false;
						FlushQueue ();

						if (decoder) decoder->Seek (0);

						eof = false;
						loopsLeft = configuredLoops;
						lastPlayedFrame.store (0);
						seekInFlight.store (false);
						state.store (STREAM_STATE_STOPPED);
						break;

					}

					case CMD_SEEK:
					{

						if (command.serial != seekSerial.load ()) break;
						int64_t frame = command.frame;
						if (frame < 0) frame = 0;
						if (frame > totalSamples) frame = totalSamples;

						bool wasPlaying = desiredPlaying;

						FlushQueue ();

						if (decoder && !decoder->Seek (frame)) {

							// The decoder refused (corrupt page, truncated file):
							// keep playing from wherever it stopped instead of
							// pretending the seek worked.
							if (command.serial == seekSerial.load ()) seekInFlight.store (false);
							break;

						}

						eof = false;
						loopsLeft = configuredLoops;
						lastPlayedFrame.store (frame);

						if (wasPlaying) {

							FillBlocks (STREAM_PREBUFFER_BLOCKS);

							if (!queueInfo.empty ()) {

								alSourcePlay (alSource);
								state.store (STREAM_STATE_PLAYING);

							} else {

								state.store (eof ? STREAM_STATE_FINISHED : STREAM_STATE_STOPPED);

							}

						} else {

							// Paused: remember where the next Play will start.
							state.store (STREAM_STATE_PAUSED);
							PublishQueue ();

						}

						if (command.serial == seekSerial.load ()) seekInFlight.store (false);
						break;

					}

					case CMD_SET_LOOPS:
					{

						configuredLoops = command.loops;
						loopsLeft = command.loops;

						break;

					}

					case CMD_DESTROY:
					{

						return true;

					}

				}

				return false;

			}


			void ResetToFrame (int64_t frame) {

				FlushQueue ();

				if (decoder) decoder->Seek (frame);

				eof = false;
				loopsLeft = configuredLoops;
				lastPlayedFrame.store (frame);
				seekInFlight.store (false);
				PublishQueue ();

			}


			// Feeder-thread only: decodes up to maxBlocks blocks into free
			// buffers and pushes them to the source with a single queue call.
			int FillBlocks (int maxBlocks) {

				if (!decoder || !alSource || maxBlocks <= 0) return 0;

				int slots = STREAM_RING_BUFFERS - (int)queueInfo.size ();
				int budget = maxBlocks;

				if (budget > slots) budget = slots;
				if (budget > (int)freeBuffers.size ()) budget = (int)freeBuffers.size ();
				if (budget > STREAM_MAX_FILL_PER_WAKE) budget = STREAM_MAX_FILL_PER_WAKE;

				if (budget <= 0) return 0;

				ALuint handles[STREAM_MAX_FILL_PER_WAKE];
				BlockInfo infos[STREAM_MAX_FILL_PER_WAKE];
				int count = 0;

				while (count < budget) {

					// Destroy () joins this thread; never make it wait out a
					// whole burst of decoding while the game is switching songs.
					if (exiting.load (std::memory_order_relaxed)) break;

					ALuint buffer = freeBuffers.back ();
					freeBuffers.pop_back ();

					int64_t start = decoder->Tell ();
					int frames = decoder->Read ((int16_t*)blockData.data (), STREAM_BLOCK_FRAMES);

					if (frames <= 0 && loopsLeft > 0 && decoder->Seek (0)) {

						loopsLeft--;
						eof = false;
						start = 0;
						frames = decoder->Read ((int16_t*)blockData.data (), STREAM_BLOCK_FRAMES);

					}

					if (frames <= 0) {

						eof = true;
						freeBuffers.push_back (buffer);
						break;

					}

					alBufferData (buffer, format, blockData.data (), frames * frameBytes, sampleRate);

					handles[count] = buffer;
					infos[count].startFrame = start;
					infos[count].frames = frames;
					count++;

					if (frames < STREAM_BLOCK_FRAMES) {

						// The file ended inside this block. Either wrap around
						// for the next loop (and keep filling) or mark EOF so
						// the queue drains into FINISHED.
						if (loopsLeft > 0 && decoder->Seek (0)) {

							loopsLeft--;
							eof = false;
							continue;

						}

						eof = true;
						break;

					}

				}

				if (count > 0) {

					// The write window covers only the bookkeeping and the
					// queue call: a time query that lands inside it retries
					// once, it never waits out a decode.
					QueueWriteBegin ();

					for (int i = 0; i < count; i++) {

						queueInfo.push_back (infos[i]);
						queuedFrames += infos[i].frames;

					}

					alSourceQueueBuffers (alSource, count, handles);

					QueueWriteEnd ();

				}

				statBlocks += count;

				return count;

			}


			void Pump () {

				if (!decoder || !alSource) return;

				statWakes++;

				int processed = ALGetInt (alSource, AL_BUFFERS_PROCESSED);

				if (processed > 0) {

					if (processed > (int)queueInfo.size ()) processed = (int)queueInfo.size ();

					if (processed > 0) {

						ALuint freed[STREAM_RING_BUFFERS];

						QueueWriteBegin ();
						alSourceUnqueueBuffers (alSource, processed, freed);

						for (int i = 0; i < processed; i++) {

							BlockInfo info = queueInfo.front ();
							queueInfo.pop_front ();
							queuedFrames -= info.frames;
							lastPlayedFrame.store (info.startFrame + info.frames);
							freeBuffers.push_back (freed[i]);

						}

						QueueWriteEnd ();

					}

				}

				FillBlocks (STREAM_MAX_FILL_PER_WAKE);

				int alState = ALGetInt (alSource, AL_SOURCE_STATE);

				if (state.load () == STREAM_STATE_PLAYING) {

					if (queueInfo.empty ()) {

						if (eof) {

							// The queue drained and the decoder has nothing
							// left. This is the only place FINISHED is set.
							state.store (STREAM_STATE_FINISHED);
							lastPlayedFrame.store (totalSamples);

						}

					} else if (alState == AL_STOPPED) {

						// OpenAL stops when its queue starves. If the feeder
						// had to refill after that, resume from the queued
						// data instead of leaving a silent source behind.
						statUnderruns++;
						alSourcePlay (alSource);

					}

				}

			}


			void ScheduleNextWake () {

				if (!desiredPlaying || state.load () == STREAM_STATE_FINISHED || !decoder || sampleRate <= 0) {

					nextWakeValid = false;
					return;

				}

				double pitch = (double)pitchValue.load ();
				if (!(pitch > 0.05)) pitch = 1.0;
				if (pitch > 8.0) pitch = 8.0;

				double blockMs = 1000.0 * (double)STREAM_BLOCK_FRAMES / (double)sampleRate / pitch;
				double queuedMs = (double)queuedFrames * 1000.0 / (double)sampleRate / pitch;

				double sleepMs;

				if (eof) {

					// The decoder has nothing left. The only remaining event is
					// the queue draining into FINISHED, so sleep for the audio
					// that is still queued instead of polling it every block
					// (and certainly not every millisecond) for three seconds.
					sleepMs = queuedMs > 1.0 ? queuedMs : 1.0;

					if (sleepMs > STREAM_EOF_SLEEP_MS) sleepMs = STREAM_EOF_SLEEP_MS;

				} else {

					// Refill when one block has been consumed. While the ring
					// is still being filled the deadline collapses to the
					// minimum and the missing blocks arrive over a handful of
					// short wakes.
					double aheadMs = queuedMs - (double)(STREAM_RING_BUFFERS - 1) * blockMs;
					sleepMs = aheadMs > 1.0 ? aheadMs : 1.0;

					if (sleepMs > STREAM_MAX_SLEEP_MS) sleepMs = STREAM_MAX_SLEEP_MS;

				}

				nextWake = std::chrono::steady_clock::now () +
					std::chrono::microseconds ((int64_t)(sleepMs * 1000.0));
				nextWakeValid = true;

			}


			// The queue head and the mixer offset have to be read as one
			// value: OpenAL measures AL_SAMPLE_OFFSET from whichever block is
			// at the head right now. A seqlock gives that without a lock, so
			// the game thread never waits for the decoder and the decoder
			// never waits for the game thread. Every mutation of the queue is
			// bracketed by these two calls; the counter is odd in between.
			void QueueWriteBegin () {

				queueSeqValue++;
				queueSeq.store (queueSeqValue, std::memory_order_release);
				std::atomic_thread_fence (std::memory_order_release);

			}


			void QueueWriteEnd () {

				snapFrontFrame.store (queueInfo.empty () ? (int64_t)-1 : queueInfo.front ().startFrame, std::memory_order_relaxed);
				snapQueuedBlocks.store ((int)queueInfo.size (), std::memory_order_relaxed);
				snapLastPlayedFrame.store (lastPlayedFrame.load (std::memory_order_relaxed), std::memory_order_relaxed);

				queueSeqValue++;
				queueSeq.store (queueSeqValue, std::memory_order_release);

			}


			void PublishQueue () {

				QueueWriteBegin ();
				QueueWriteEnd ();

			}


			void FlushQueue () {

				if (!alSource) return;

				QueueWriteBegin ();

				alSourceStop (alSource);

				// Detaching the buffer is the only reliable way to drop buffers
				// that have been queued but not played yet. It also leaves the
				// source ready for a fresh queue.
				alSourcei (alSource, AL_BUFFER, 0);

				queueInfo.clear ();
				freeBuffers.clear ();
				queuedFrames = 0;
				lastReportedFrame.store (-1);

				for (int i = 0; i < STREAM_RING_BUFFERS; i++) freeBuffers.push_back (alBuffers[i]);

				QueueWriteEnd ();

			}


			ALuint alSource;
			ALuint alBuffers[STREAM_RING_BUFFERS];
			StreamDecoder* decoder;
			int channels;
			int frameBytes;
			int format;
			int sampleRate;
			int64_t totalSamples;
			std::vector<uint8_t> blockData;

			// Feeder thread only. Nothing outside ThreadLoop () touches these,
			// so the queue never needs a lock: the time query reads the
			// published snapshot above instead.
			std::vector<ALuint> freeBuffers;
			std::deque<BlockInfo> queueInfo;
			std::deque<Command> pendingCommands;
			int64_t queuedFrames;
			std::chrono::steady_clock::time_point nextWake;
			bool nextWakeValid;
			bool desiredPlaying;
			bool eof;
			int loopsLeft;
			int configuredLoops;
			long long statWakes;
			long long statBlocks;
			long long statUnderruns;

			std::atomic<bool> destroyed;
			std::atomic<bool> exiting;
			std::atomic<int> state;

			std::mutex commandMutex;
			std::condition_variable commandCv;
			std::deque<Command> commands;
			std::thread thread;
			bool threadStarted;

			std::atomic<bool> seekInFlight;
			std::atomic<double> seekTargetMs;
			std::atomic<int> seekSerial;
			std::atomic<int64_t> lastPlayedFrame;
			std::atomic<float> pitchValue;
			std::atomic<bool> reschedule;

			// Seqlock-protected snapshot of the queue head for GetTimeMs ().
			uint32_t queueSeqValue;
			std::atomic<uint32_t> queueSeq;
			std::atomic<int64_t> snapFrontFrame;
			std::atomic<int> snapQueuedBlocks;
			std::atomic<int64_t> snapLastPlayedFrame;

			// Readers only; the feeder resets it to -1 when it flushes.
			std::atomic<int64_t> lastReportedFrame;

	};


	// Handles stay small: the feeder thread owns the AL objects, so Haxe only
	// ever passes an integer around and no native pointer can outlive the
	// registry entry.
	static std::mutex sRegistryMutex;
	// shared_ptr keeps a source alive while another thread is still inside a
	// query (the Haxe timer polls time every 25 ms, dispose can race it).
	static std::map<int, std::shared_ptr<StreamSource>> sSources;
	static int sNextSourceId = 1;


	static std::shared_ptr<StreamSource> LookupSource (int id) {

		std::lock_guard<std::mutex> lock (sRegistryMutex);
		std::map<int, std::shared_ptr<StreamSource>>::iterator it = sSources.find (id);

		if (it == sSources.end ()) return std::shared_ptr<StreamSource> ();

		return it->second;

	}


}


extern "C" {


	static value lime_stream_set_info (value audioBuffer, int channels, int sampleRate, int64_t totalSamples) {

		static int id_bitsPerSample = -1;
		static int id_channels = -1;
		static int id_sampleRate = -1;
		static int id_totalSamples = -1;

		if (id_bitsPerSample < 0) {

			id_bitsPerSample = val_id ("bitsPerSample");
			id_channels = val_id ("channels");
			id_sampleRate = val_id ("sampleRate");
			id_totalSamples = val_id ("__streamTotalSamples");

		}

		alloc_field (audioBuffer, id_bitsPerSample, alloc_int (16));
		alloc_field (audioBuffer, id_channels, alloc_int (channels));
		alloc_field (audioBuffer, id_sampleRate, alloc_int (sampleRate));
		alloc_field (audioBuffer, id_totalSamples, alloc_int ((int)totalSamples));

		return audioBuffer;

	}


	static const uint8_t* StreamValueBytes (value data, int* outLength) {

		static int id_length = -1;
		static int id_b = -1;

		if (id_length < 0) {

			id_length = val_id ("length");
			id_b = val_id ("b");

		}

		int length = val_int (val_field (data, id_length));

		if (length <= 0) {

			*outLength = 0;
			return NULL;

		}

		value _b = val_field (data, id_b);
		const uint8_t* bytes;

		if (val_is_string (_b)) {

			bytes = (const uint8_t*)val_string (_b);

		} else {

			bytes = (const uint8_t*)buffer_data (val_to_buffer (_b));

		}

		*outLength = length;
		return bytes;

	}


	static value lime_stream_probe_bytes (value data, value audioBuffer) {

		if (val_is_null (data) || val_is_null (audioBuffer)) return alloc_null ();

		int length = 0;
		const uint8_t* bytes = StreamValueBytes (data, &length);

		if (!bytes) return alloc_null ();

		int channels, sampleRate;
		int64_t totalSamples;

		if (!lime::StreamProbeMemory (bytes, (size_t)length, &channels, &sampleRate, &totalSamples)) {

			return alloc_null ();

		}

		return lime_stream_set_info (audioBuffer, channels, sampleRate, totalSamples);

	}


	static value lime_stream_probe_file (value path, value audioBuffer) {

		if (val_is_null (path) || val_is_null (audioBuffer)) return alloc_null ();

		int channels, sampleRate;
		int64_t totalSamples;

		if (!lime::StreamProbeFile (val_string (path), &channels, &sampleRate, &totalSamples)) {

			return alloc_null ();

		}

		return lime_stream_set_info (audioBuffer, channels, sampleRate, totalSamples);

	}


	static int lime_stream_source_create_common (lime::StreamDecoder* decoder, value bytesValue) {

		if (!decoder) return -1;

		lime::StreamSource* source = new lime::StreamSource ();
		source->valueRoot = NULL;

		if (!val_is_null (bytesValue)) {

			value* root = alloc_root ();
			*root = bytesValue;
			source->valueRoot = root;

		}

		if (!source->Initialize (decoder)) {

			if (source->valueRoot) {

				free_root (source->valueRoot);
				source->valueRoot = NULL;

			}

			delete source;
			return -1;

		}

		std::lock_guard<std::mutex> lock (lime::sRegistryMutex);

		int id = lime::sNextSourceId++;
		lime::sSources[id] = std::shared_ptr<lime::StreamSource> (source);

		return id;

	}


	static int lime_stream_source_create_file (value path) {

		if (val_is_null (path)) return -1;

		lime::StreamDecoder* decoder = lime::StreamOpenFileDecoder (val_string (path));

		return lime_stream_source_create_common (decoder, alloc_null ());

	}


	static int lime_stream_source_create_bytes (value data) {

		if (val_is_null (data)) return -1;

		int length = 0;
		const uint8_t* bytes = StreamValueBytes (data, &length);

		if (!bytes) return -1;

		lime::StreamDecoder* decoder = lime::StreamOpenMemoryDecoder (bytes, (size_t)length);

		if (!decoder) return -1;

		return lime_stream_source_create_common (decoder, data);

	}


	static void lime_stream_source_destroy (int id) {

		std::shared_ptr<lime::StreamSource> source;

		{

			std::lock_guard<std::mutex> lock (lime::sRegistryMutex);

			std::map<int, std::shared_ptr<lime::StreamSource>>::iterator it = lime::sSources.find (id);

			if (it == lime::sSources.end ()) return;

			source = it->second;
			lime::sSources.erase (it);

		}

		// Any concurrent query holds its own reference, so the object outlives
		// the registry entry; Destroy () is only reached once.
		if (source) source->Destroy ();

	}


	static void lime_stream_source_play (int handle) {

		std::shared_ptr<lime::StreamSource> source = lime::LookupSource (handle);
		if (source) source->Play ();

	}


	static void lime_stream_source_pause (int handle) {

		std::shared_ptr<lime::StreamSource> source = lime::LookupSource (handle);
		if (source) source->Pause ();

	}


	static void lime_stream_source_stop (int handle) {

		std::shared_ptr<lime::StreamSource> source = lime::LookupSource (handle);
		if (source) source->Stop ();

	}


	static void lime_stream_source_seek (int handle, double fileMs) {

		std::shared_ptr<lime::StreamSource> source = lime::LookupSource (handle);
		if (source) source->Seek (fileMs);

	}


	static void lime_stream_source_set_loops (int handle, double loops) {

		std::shared_ptr<lime::StreamSource> source = lime::LookupSource (handle);
		if (source) source->SetLoops ((int)loops);

	}


	static void lime_stream_source_set_pitch (int handle, double pitch) {

		std::shared_ptr<lime::StreamSource> source = lime::LookupSource (handle);
		if (source) source->SetPitch ((float)pitch);

	}


	static void lime_stream_source_set_gain (int handle, double gain) {

		std::shared_ptr<lime::StreamSource> source = lime::LookupSource (handle);
		if (source) source->SetGain ((float)gain);

	}


	static void lime_stream_source_set_position (int handle, double x, double y, double z) {

		std::shared_ptr<lime::StreamSource> source = lime::LookupSource (handle);

		if (source) source->SetPosition ((float)x, (float)y, (float)z);

	}


	static double lime_stream_source_get_time (int handle) {

		std::shared_ptr<lime::StreamSource> source = lime::LookupSource (handle);
		if (!source) return 0;
		return source->GetTimeMs ();

	}


	static int lime_stream_source_get_state (int handle) {

		std::shared_ptr<lime::StreamSource> source = lime::LookupSource (handle);
		if (!source) return 0;
		return source->GetState ();

	}


	static double lime_stream_source_get_pitch (int handle) {

		std::shared_ptr<lime::StreamSource> source = lime::LookupSource (handle);
		if (!source) return 1;
		return source->GetPitch ();

	}


	static double lime_stream_source_get_gain (int handle) {

		std::shared_ptr<lime::StreamSource> source = lime::LookupSource (handle);
		if (!source) return 1;
		return source->GetGain ();

	}


	static value lime_stream_source_get_position (int handle, value out) {

		std::shared_ptr<lime::StreamSource> source = lime::LookupSource (handle);

		if (!source || val_is_null (out)) return alloc_null ();

		static int id_x = val_id ("x");
		static int id_y = val_id ("y");
		static int id_z = val_id ("z");

		float x = 0, y = 0, z = 0;
		source->GetPosition (&x, &y, &z);

		alloc_field (out, id_x, alloc_float (x));
		alloc_field (out, id_y, alloc_float (y));
		alloc_field (out, id_z, alloc_float (z));

		return out;

	}


	DEFINE_PRIME2 (lime_stream_probe_bytes);
	DEFINE_PRIME2 (lime_stream_probe_file);
	DEFINE_PRIME1 (lime_stream_source_create_file);
	DEFINE_PRIME1 (lime_stream_source_create_bytes);
	DEFINE_PRIME1v (lime_stream_source_destroy);
	DEFINE_PRIME1v (lime_stream_source_play);
	DEFINE_PRIME1v (lime_stream_source_pause);
	DEFINE_PRIME1v (lime_stream_source_stop);
	DEFINE_PRIME2v (lime_stream_source_seek);
	DEFINE_PRIME2v (lime_stream_source_set_loops);
	DEFINE_PRIME2v (lime_stream_source_set_pitch);
	DEFINE_PRIME2v (lime_stream_source_set_gain);
	DEFINE_PRIME4v (lime_stream_source_set_position);
	DEFINE_PRIME1 (lime_stream_source_get_time);
	DEFINE_PRIME1 (lime_stream_source_get_state);
	DEFINE_PRIME1 (lime_stream_source_get_pitch);
	DEFINE_PRIME1 (lime_stream_source_get_gain);
	DEFINE_PRIME2 (lime_stream_source_get_position);


}


#endif // __EMSCRIPTEN__
#endif // LIME_HASHLINK
