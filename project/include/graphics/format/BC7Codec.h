#ifndef LIME_GRAPHICS_FORMAT_BC7CODEC_H
#define LIME_GRAPHICS_FORMAT_BC7CODEC_H

#include <stdint.h>

namespace lime {

	// Encode BGRA pixels (premultiplied alpha, the layout BitmapData keeps on
	// the CPU) into BC7 blocks. quality is bc7enc's uber level 0..4. threads
	// <= 0 picks the hardware concurrency. Returns the block count written, or
	// 0 for invalid input.
	int BC7Encode(const uint8_t* source, uint8_t* destination, int width, int height, int quality, int threads);

	// Decode BC7 blocks back into BGRA pixels. The decoder is used when a
	// compressed texture has to be turned back into CPU pixels.
	int BC7Decode(const uint8_t* source, uint8_t* destination, int width, int height, int threads);

}

#endif
