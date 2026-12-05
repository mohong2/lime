#include <graphics/format/BC7Codec.h>

#include "bc7/bc7enc.h"
#include "bc7/bc7decomp.h"

#include <algorithm>
#include <thread>
#include <vector>

namespace {

int pickThreads(int requested, int blockRows)
{
	int count = requested > 0 ? requested : (int)std::thread::hardware_concurrency();
	if (count < 1) count = 1;
	if (count > 32) count = 32;
	if (count > blockRows) count = blockRows;
	return count < 1 ? 1 : count;
}

void encodeRows(const uint8_t* source, uint8_t* destination, int width, int height,
	int blockRowStart, int blockRowEnd, const bc7enc_compress_block_params* params)
{
	const int blocksWide = (width + 3) / 4;
	for (int by = blockRowStart; by < blockRowEnd; by++)
	{
		for (int bx = 0; bx < blocksWide; bx++)
		{
			bc7decomp::color_rgba pixels[16];
			for (int y = 0; y < 4; y++)
			{
				int sy = by * 4 + y;
				if (sy >= height) sy = height - 1;
				const uint8_t* row = source + (size_t)sy * (size_t)width * 4;
				for (int x = 0; x < 4; x++)
				{
					int sx = bx * 4 + x;
					if (sx >= width) sx = width - 1;
					const uint8_t* p = row + (size_t)sx * 4;
					// BitmapData stores BGRA; BC7 wants RGBA.
					pixels[y * 4 + x].set_noclamp_rgba(p[2], p[1], p[0], p[3]);
				}
			}
			bc7enc_compress_block(destination + ((size_t)by * blocksWide + bx) * 16, pixels, params);
		}
	}
}

void decodeRows(const uint8_t* source, uint8_t* destination, int width, int height,
	int blockRowStart, int blockRowEnd)
{
	const int blocksWide = (width + 3) / 4;
	for (int by = blockRowStart; by < blockRowEnd; by++)
	{
		for (int bx = 0; bx < blocksWide; bx++)
		{
			bc7decomp::color_rgba pixels[16];
			bc7decomp::unpack_bc7(source + ((size_t)by * blocksWide + bx) * 16, pixels);
			for (int y = 0; y < 4; y++)
			{
				int sy = by * 4 + y;
				if (sy >= height) continue;
				uint8_t* row = destination + (size_t)sy * (size_t)width * 4;
				for (int x = 0; x < 4; x++)
				{
					int sx = bx * 4 + x;
					if (sx >= width) continue;
					uint8_t* p = row + (size_t)sx * 4;
					const bc7decomp::color_rgba& c = pixels[y * 4 + x];
					// Write back the premultiplied BGRA layout BitmapData expects.
					p[0] = c.b;
					p[1] = c.g;
					p[2] = c.r;
					p[3] = c.a;
				}
			}
		}
	}
}

}

namespace lime {

	int BC7Encode(const uint8_t* source, uint8_t* destination, int width, int height, int quality, int threads)
	{
		if (source == nullptr || destination == nullptr || width <= 0 || height <= 0) return 0;

		static bool initialized = false;
		if (!initialized)
		{
			bc7enc_compress_block_init();
			initialized = true;
		}

		bc7enc_compress_block_params params;
		bc7enc_compress_block_params_init(&params);
		// Linear (RGB) weights are both faster and measurably closer to the
		// source on this engine's art than the perceptual default, so the
		// load-time encoder uses them for every texture.
		bc7enc_compress_block_params_init_linear_weights(&params);
		if (quality < 0) quality = 0;
		if (quality > BC7ENC_MAX_UBER_LEVEL) quality = BC7ENC_MAX_UBER_LEVEL;
		params.m_uber_level = (uint32_t)quality;

		const int blockRows = (height + 3) / 4;
		const int count = pickThreads(threads, blockRows);
		if (count <= 1)
		{
			encodeRows(source, destination, width, height, 0, blockRows, &params);
		}
		else
		{
			std::vector<std::thread> workers;
			workers.reserve(count);
			const int perThread = (blockRows + count - 1) / count;
			for (int i = 0; i < count; i++)
			{
				int start = i * perThread;
				int end = std::min(blockRows, start + perThread);
				if (start >= end) break;
				workers.emplace_back(encodeRows, source, destination, width, height, start, end, &params);
			}
			for (size_t i = 0; i < workers.size(); i++) workers[i].join();
		}

		return blockRows * ((width + 3) / 4);
	}

	int BC7Decode(const uint8_t* source, uint8_t* destination, int width, int height, int threads)
	{
		if (source == nullptr || destination == nullptr || width <= 0 || height <= 0) return 0;

		const int blockRows = (height + 3) / 4;
		const int count = pickThreads(threads, blockRows);
		if (count <= 1)
		{
			decodeRows(source, destination, width, height, 0, blockRows);
		}
		else
		{
			std::vector<std::thread> workers;
			workers.reserve(count);
			const int perThread = (blockRows + count - 1) / count;
			for (int i = 0; i < count; i++)
			{
				int start = i * perThread;
				int end = std::min(blockRows, start + perThread);
				if (start >= end) break;
				workers.emplace_back(decodeRows, source, destination, width, height, start, end);
			}
			for (size_t i = 0; i < workers.size(); i++) workers[i].join();
		}

		return blockRows * ((width + 3) / 4);
	}

}
