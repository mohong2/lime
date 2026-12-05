#include <graphics/format/ASTCCodec.h>

#include "astc/astcenc.h"

#include <mutex>
#include <thread>
#include <vector>

namespace {

// BGRA <-> RGBA. The same selector list is its own inverse (R and B swap), so
// the encoder can read the BitmapData buffer directly and the decoder can write
// it back directly, with no intermediate copy. ASTC is a block format that
// stores RGBA, and astcenc applies the swizzle inside its own image loops.
const astcenc_swizzle BGRA_SWIZZLE = { ASTCENC_SWZ_B, ASTCENC_SWZ_G, ASTCENC_SWZ_R, ASTCENC_SWZ_A };

// astcenc serialises compress and decompress work through the context, and one
// context can only handle one image at a time, so the two directions keep their
// own context. That also lets a CPU pixel read (main thread) decode while the
// load-time worker is still encoding another image.
struct Codec
{
	astcenc_context* context = nullptr;
	int threads = 0;
	int effort = -1;
	bool broken = false;
};

Codec gEncoder;
Codec gDecoder;
std::mutex gEncoderMutex;
std::mutex gDecoderMutex;
int gLastError = 0;

int clampThreads(int requested)
{
	int count = requested > 0 ? requested : (int)std::thread::hardware_concurrency();
	if (count < 1) count = 1;
	if (count > 32) count = 32;
	return count;
}

void resetCodec(Codec& codec)
{
	if (codec.context != nullptr)
	{
		astcenc_context_free(codec.context);
		codec.context = nullptr;
	}
	codec.threads = 0;
	codec.effort = -1;
}

// Rebuilds the context when the thread count or (for the encoder) the effort
// level changed. Returns false once the codec has proven unusable.
bool ensureCodec(Codec& codec, std::mutex& lock, int effort, int threads)
{
	std::lock_guard<std::mutex> guard(lock);
	if (codec.broken) return false;
	if (codec.context != nullptr && codec.threads == threads && (effort < 0 || codec.effort == effort)) return true;

	resetCodec(codec);

	unsigned int flags = 0;
	// Premultiplied alpha already folds the coverage into the colour, so there
	// is no separate alpha weighting to apply. Linear (not perceptual) error is
	// what the BC7 path uses on this art too.
	if (effort < 0) flags |= ASTCENC_FLG_DECOMPRESS_ONLY;

	float quality = effort < 0 ? ASTCENC_PRE_FASTEST : (float)effort;
	if (quality < 0.0f) quality = 0.0f;
	if (quality > 100.0f) quality = 100.0f;

	astcenc_config config;
	astcenc_error status = astcenc_config_init(ASTCENC_PRF_LDR, 4, 4, 1, quality, flags, &config);
	if (status != ASTCENC_SUCCESS)
	{
		gLastError = (int)status;
		codec.broken = true;
		return false;
	}

	astcenc_context* context = nullptr;
	status = astcenc_context_alloc(&config, (unsigned int)threads, &context);
	if (status != ASTCENC_SUCCESS || context == nullptr)
	{
		gLastError = (int)status;
		codec.broken = true;
		return false;
	}

	codec.context = context;
	codec.threads = threads;
	codec.effort = effort;
	return true;
}

}

namespace lime {

	int ASTCEncode(const uint8_t* source, uint8_t* destination, int width, int height, int effort, int threads)
	{
		if (source == nullptr || destination == nullptr || width <= 0 || height <= 0) return 0;

		int count = clampThreads(threads);
		if (!ensureCodec(gEncoder, gEncoderMutex, effort, count)) return 0;

		astcenc_context* context = gEncoder.context;
		if (context == nullptr) return 0;

		astcenc_image image;
		image.dim_x = (unsigned int)width;
		image.dim_y = (unsigned int)height;
		image.dim_z = 1;
		image.data_type = ASTCENC_TYPE_U8;
		void* slice = (void*)source;
		image.data = &slice;

		const size_t blocksWide = (size_t)((width + 3) / 4);
		const size_t blocksHigh = (size_t)((height + 3) / 4);
		const size_t blockBytes = blocksWide * blocksHigh * 16;

		astcenc_error status = ASTCENC_SUCCESS;
		if (count <= 1)
		{
			status = astcenc_compress_image(context, &image, &BGRA_SWIZZLE, destination, blockBytes, 0);
		}
		else
		{
			// astcenc hands out blocks through a shared work queue: every thread
			// calls the same function with its own index and returns when the
			// image is finished. Each thread still reports its own status.
			std::vector<astcenc_error> statuses((size_t)count, ASTCENC_SUCCESS);
			std::vector<std::thread> workers;
			workers.reserve((size_t)count);
			for (int i = 0; i < count; i++)
			{
				workers.emplace_back([&image, &statuses, context, destination, blockBytes, i]() {
					statuses[(size_t)i] = astcenc_compress_image(context, &image, &BGRA_SWIZZLE, destination, blockBytes, (unsigned int)i);
				});
			}
			for (size_t i = 0; i < workers.size(); i++) workers[i].join();
			for (size_t i = 0; i < statuses.size(); i++)
			{
				if (statuses[i] != ASTCENC_SUCCESS) { status = statuses[i]; break; }
			}
			// The queue is drained, so nothing is inside the context any more.
			astcenc_compress_reset(context);
		}

		if (status != ASTCENC_SUCCESS)
		{
			gLastError = (int)status;
			return 0;
		}

		gLastError = 0;
		return (int)(blocksWide * blocksHigh);
	}

	int ASTCDecode(const uint8_t* source, uint8_t* destination, int width, int height, int threads)
	{
		if (source == nullptr || destination == nullptr || width <= 0 || height <= 0) return 0;

		int count = clampThreads(threads);
		if (!ensureCodec(gDecoder, gDecoderMutex, -1, count)) return 0;

		astcenc_context* context = gDecoder.context;
		if (context == nullptr) return 0;

		astcenc_image image;
		image.dim_x = (unsigned int)width;
		image.dim_y = (unsigned int)height;
		image.dim_z = 1;
		image.data_type = ASTCENC_TYPE_U8;
		void* slice = (void*)destination;
		image.data = &slice;

		const size_t blocksWide = (size_t)((width + 3) / 4);
		const size_t blocksHigh = (size_t)((height + 3) / 4);
		const size_t blockBytes = blocksWide * blocksHigh * 16;

		astcenc_error status = ASTCENC_SUCCESS;
		if (count <= 1)
		{
			status = astcenc_decompress_image(context, source, blockBytes, &image, &BGRA_SWIZZLE, 0);
		}
		else
		{
			std::vector<astcenc_error> statuses((size_t)count, ASTCENC_SUCCESS);
			std::vector<std::thread> workers;
			workers.reserve((size_t)count);
			for (int i = 0; i < count; i++)
			{
				workers.emplace_back([&image, &statuses, context, source, blockBytes, i]() {
					statuses[(size_t)i] = astcenc_decompress_image(context, source, blockBytes, &image, &BGRA_SWIZZLE, (unsigned int)i);
				});
			}
			for (size_t i = 0; i < workers.size(); i++) workers[i].join();
			for (size_t i = 0; i < statuses.size(); i++)
			{
				if (statuses[i] != ASTCENC_SUCCESS) { status = statuses[i]; break; }
			}
			astcenc_decompress_reset(context);
		}

		if (status != ASTCENC_SUCCESS)
		{
			gLastError = (int)status;
			return 0;
		}

		gLastError = 0;
		return (int)(blocksWide * blocksHigh);
	}

	int ASTCLastError()
	{
		return gLastError;
	}

	int ASTCReady()
	{
		std::lock_guard<std::mutex> guard(gEncoderMutex);
		if (gEncoder.broken) return 0;
		if (gEncoder.context != nullptr) return 1;

		astcenc_config config;
		astcenc_error status = astcenc_config_init(ASTCENC_PRF_LDR, 4, 4, 1, ASTCENC_PRE_FASTEST, 0, &config);
		if (status != ASTCENC_SUCCESS)
		{
			gLastError = (int)status;
			gEncoder.broken = true;
			return 0;
		}
		return 1;
	}

}
