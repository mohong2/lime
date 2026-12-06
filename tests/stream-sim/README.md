# Stream audio simulator

A standalone harness for the streaming audio path (`project/src/media/StreamSource.cpp`).
It links the real feeder thread and the real MP3 decoder against a **simulated
OpenAL device** whose mixer consumes queued frames in real time, so the ring
buffer, the wake scheduling and the reported time can be exercised without an
audio device, a window, or the game.

## What it checks

| test | what it proves |
|---|---|
| playthrough | the ring never runs dry while playing; reported time tracks the mixer and never goes backwards; FINISHED arrives promptly with the file length |
| seek | a seek lands on the target, playback resumes, and nothing is left starved |
| pause/resume | time freezes while paused and continues afterwards |
| loop | a looping stream wraps back and still reports FINISHED after the last pass |
| dispose | destroying a playing stream does not block on the decoder |

The simulator also records the wake cadence (`AL_BUFFERS_PROCESSED` polls),
the queue depth and the OpenAL call counts, which is how the current
implementation was tuned and how it is compared against the previous
5 ms polling version.

## Building

Needs MSVC (`cl.exe` on `PATH`, i.e. a Developer PowerShell) and
`project/lib/drmp3`. Nothing else - the OpenAL and CFFI headers it uses are the
stubs in `include/`.

    .\build.ps1          # current implementation  -> stream-sim.exe
    .\build.ps1 -Old     # 5 ms polling version    -> stream-sim-old.exe

## Running

    .\stream-sim.exe <file.mp3> <durationMs>

Any MP3 works; a 12 second file keeps the whole suite under ~35 s:

    ffmpeg -f lavfi -i "sine=frequency=440:duration=12:sample_rate=44100" -ac 2 -b:a 128k test-12s.mp3

`durationMs` must be the length the *decoder* reports (it includes MP3 encoder
padding), which is what `AudioBuffer.__streamTotalSamples` becomes. A run prints
it as the playthrough's `finalTime`; for a 12 second sine through LAME it is
12069.

Set `SEIUN_STREAM_TRACE=1` to get one line per stream from the native code
itself (`wakes`, decoded blocks, underruns) - the same switch is available in
the game build for field diagnostics.

## Old vs new (same harness, same 12 s file, Windows x64)

| | 5 ms polling | event driven |
|---|---|---|
| feeder wakes, 12 s song | 2088 | **108** |
| feeder wakes, whole suite | 5140 | **394** |
| OpenAL calls, whole suite | 15021 | **5728** |
| process CPU, whole suite | ~359 ms | **~156 ms** |

Both pass every test, so the numbers are the cost of keeping the same ring
filled, not a behaviour change.
