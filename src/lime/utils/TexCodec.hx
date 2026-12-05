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
}
