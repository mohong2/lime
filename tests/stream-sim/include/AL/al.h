#ifndef LIME_TEST_AL_AL_H
#define LIME_TEST_AL_AL_H

// A simulated OpenAL surface: just the subset StreamSource.cpp calls, backed by
// a mixer thread that consumes frames in real time (see sim_al.cpp). It exists
// so the feeder thread, the ring accounting and the reported time can be
// exercised without an audio device.

#include <stddef.h>

typedef unsigned int ALuint;
typedef int ALint;
typedef int ALenum;
typedef float ALfloat;
typedef int ALsizei;
typedef char ALboolean;
typedef void ALvoid;

#define AL_NO_ERROR                          0x0000
#define AL_INVALID_ENUM                      0xA002
#define AL_INVALID_VALUE                     0xA003
#define AL_INVALID_OPERATION                 0xA004

#define AL_SOURCE_STATE                      0x1010
#define AL_INITIAL                           0x1011
#define AL_PLAYING                           0x1012
#define AL_PAUSED                            0x1013
#define AL_STOPPED                           0x1014
#define AL_BUFFERS_QUEUED                    0x1015
#define AL_BUFFERS_PROCESSED                 0x1016

#define AL_BUFFER                            0x1009
#define AL_GAIN                              0x100A
#define AL_POSITION                          0x1004
#define AL_PITCH                             0x1003
#define AL_SAMPLE_OFFSET                     0x1025
#define AL_BYTE_OFFSET                       0x1024

#define AL_FORMAT_MONO16                     0x1101
#define AL_FORMAT_STEREO16                   0x1103

#define AL_NONE                              0

ALenum alGetError (void);

void alGenBuffers (ALsizei n, ALuint* buffers);
void alDeleteBuffers (ALsizei n, const ALuint* buffers);

void alGenSources (ALsizei n, ALuint* sources);
void alDeleteSources (ALsizei n, const ALuint* sources);

void alSourcePlay (ALuint source);
void alSourcePause (ALuint source);
void alSourceStop (ALuint source);
void alSourceRewind (ALuint source);

void alSourcei (ALuint source, ALenum param, ALint value);
void alSourcef (ALuint source, ALenum param, ALfloat value);
void alSource3f (ALuint source, ALenum param, ALfloat v1, ALfloat v2, ALfloat v3);

void alGetSourcei (ALuint source, ALenum param, ALint* value);
void alGetSourcef (ALuint source, ALenum param, ALfloat* value);
void alGetSource3f (ALuint source, ALenum param, ALfloat* v1, ALfloat* v2, ALfloat* v3);

void alBufferData (ALuint buffer, ALenum format, const ALvoid* data, ALsizei size, ALsizei freq);
void alSourceQueueBuffers (ALuint source, ALsizei n, const ALuint* buffers);
void alSourceUnqueueBuffers (ALuint source, ALsizei n, ALuint* buffers);

void alDistanceModel (ALenum model);

#endif
