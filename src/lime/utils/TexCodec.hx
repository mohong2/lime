package lime.utils;

import haxe.io.Bytes;
#if (lime_cffi && !macro && cpp)
import lime._internal.backend.native.NativeCFFI;
#end

/**
	Thin Haxe binding for the BC7 codec that lives in lime's native library.

	The codec is used by the engine at load time: a decoded BGRA buffer (the
	premultiplied layout openfl's BitmapData keeps) is compressed into BC7 blocks
	so the GPU receives one quarter of the RGBA bytes. decodeBC7 is the reverse
	operation, used when a compressed texture has to be read back as CPU pixels.

	This is deliberately not the public texture API: callers still own the
	BitmapData and the GL upload. It only turns pixels into blocks and back.
**/
@:access(lime._internal.backend.native.NativeCFFI)
class TexCodec
{
	public static inline var MAX_QUALITY:Int = 4;

	/** astcenc effort range: 0 is fastest, 100 is exhaustive. */
	public static inline var MAX_ASTC_EFFORT:Int = 100;

	/**
		Compress BGRA pixels into BC7 blocks.

		@param source       A view over the premultiplied BGRA pixels, width*height*4 bytes.
		@param destination  The block buffer, ceil(width/4)*ceil(height/4)*16 bytes.
		@param quality      bc7enc uber level, 0 (fast) to 4 (slowest, best).
		@param threads      Worker threads inside the codec; <= 0 picks the CPU count.
		@return             true when the blocks were written.
	**/
	public static function encodeBC7(source:ArrayBufferView, destination:Bytes, width:Int, height:Int, quality:Int = 0, threads:Int = 0):Bool
	{
		#if (lime_cffi && !macro && cpp)
		if (source == null || destination == null || width <= 0 || height <= 0) return false;
		var sourcePointer:Float = DataPointer.fromArrayBufferView(source);
		var destinationPointer:Float = DataPointer.fromBytes(destination);
		return NativeCFFI.lime_bc7_encode(sourcePointer, destinationPointer, width, height, quality, threads) != 0;
		#else
		return false;
		#end
	}

	/**
		Expand BC7 blocks back into premultiplied BGRA pixels.
	**/
	public static function decodeBC7(source:Bytes, destination:Bytes, width:Int, height:Int, threads:Int = 0):Bool
	{
		#if (lime_cffi && !macro && cpp)
		if (source == null || destination == null || width <= 0 || height <= 0) return false;
		var sourcePointer:Float = DataPointer.fromBytes(source);
		var destinationPointer:Float = DataPointer.fromBytes(destination);
		return NativeCFFI.lime_bc7_decode(sourcePointer, destinationPointer, width, height, threads) != 0;
		#else
		return false;
		#end
	}

	/**
		Compress BGRA pixels into 4x4 ASTC blocks.

		A 4x4 ASTC block is 16 bytes, exactly like BC7, so the payload is the
		same width*height bytes and the engine can treat the two formats
		identically apart from the GL enum it uploads them with.

		@param source       A view over the premultiplied BGRA pixels, width*height*4 bytes.
		@param destination  The block buffer, ceil(width/4)*ceil(height/4)*16 bytes.
		@param effort       astcenc quality 0 (fastest) to 100 (exhaustive).
		@param threads      Worker threads inside the codec; <= 0 picks the CPU count.
		@return             true when the blocks were written.
	**/
	public static function encodeASTC(source:ArrayBufferView, destination:Bytes, width:Int, height:Int, effort:Int = 10,
			threads:Int = 0):Bool
	{
		#if (lime_cffi && !macro && cpp)
		if (source == null || destination == null || width <= 0 || height <= 0) return false;
		var sourcePointer:Float = DataPointer.fromArrayBufferView(source);
		var destinationPointer:Float = DataPointer.fromBytes(destination);
		return NativeCFFI.lime_astc_encode(sourcePointer, destinationPointer, width, height, effort, threads) != 0;
		#else
		return false;
		#end
	}

	/**
		Expand 4x4 ASTC blocks back into premultiplied BGRA pixels.
	**/
	public static function decodeASTC(source:Bytes, destination:Bytes, width:Int, height:Int, threads:Int = 0):Bool
	{
		#if (lime_cffi && !macro && cpp)
		if (source == null || destination == null || width <= 0 || height <= 0) return false;
		var sourcePointer:Float = DataPointer.fromBytes(source);
		var destinationPointer:Float = DataPointer.fromBytes(destination);
		return NativeCFFI.lime_astc_decode(sourcePointer, destinationPointer, width, height, threads) != 0;
		#else
		return false;
		#end
	}

	/**
		True when this build can create a 4x4 ASTC context on this CPU. Unlike a
		round trip this does not encode anything, so it is cheap enough for a
		one-off capability check.
	**/
	public static function astcReady():Bool
	{
		#if (lime_cffi && !macro && cpp)
		try
		{
			return NativeCFFI.lime_astc_ready() != 0;
		}
		catch (e:Dynamic) {}
		#end
		return false;
	}

	/**
		Last astcenc status from encodeASTC/decodeASTC: 0 is success, anything
		else is the raw astcenc_error value (1 out of memory, 2 bad CPU float,
		3 bad parameter, 4 bad block size, 5 bad profile, 6 bad quality...).
	**/
	public static function astcLastError():Int
	{
		#if (lime_cffi && !macro && cpp)
		try
		{
			return NativeCFFI.lime_astc_last_error();
		}
		catch (e:Dynamic) {}
		#end
		return -1;
	}
}
