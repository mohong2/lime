#ifndef LIME_GRAPHICS_FORMAT_ASTCCODEC_H
#define LIME_GRAPHICS_FORMAT_ASTCCODEC_H

#include <stdint.h>

namespace lime {

	// Encode BGRA pixels (premultiplied alpha, the layout BitmapData keeps on
	// the CPU) into 4x4 ASTC blocks. effort is the astcenc quality level 0..100
	// (0 is fastest, 100 is exhaustive); threads <= 0 picks the hardware
	// concurrency. Returns the block count written, or 0 for invalid input or a
	// codec error (see ASTCLastError for the astcenc status code).
	int ASTCEncode(const uint8_t* source, uint8_t* destination, int width, int height, int effort, int threads);

	// Decode 4x4 ASTC blocks back into BGRA pixels. The decoder is used when a
	// compressed texture has to be turned back into CPU pixels.
	int ASTCDecode(const uint8_t* source, uint8_t* destination, int width, int height, int threads);

	// Last astcenc error code from ASTCEncode/ASTCDecode (0 is success). Only
	// meant for diagnostics; the value is a plain int so the Haxe side does not
	// need the astcenc enums.
	int ASTCLastError();

	// True when a 4x4 LDR context could be created on this build/CPU.
	int ASTCReady();

}

#endif
