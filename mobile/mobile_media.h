// The phone's own audio and video decoders (MediaCodec / AVFoundation), for what the desktop app leaves to Windows or ffmpeg.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace MobileMedia
{
	// The first audio track of a file as 16-bit samples; `samples` is allocated with new[].
	bool decodeAudio(const std::string& file, int16_t*& samples, uint32_t& channels, uint32_t& sampleRate, uint64_t& frames, std::string& error);

	bool probeVideo(const std::string& file, int& width, int& height, double& duration);

	// Decodes from `start` (seconds) as NV12 pictures of width x height. `frame` gets each picture with
	// its time and returns false to stop; `stopping` is asked between steps. False = could not decode.
	bool decodeVideo(const std::string& file, double start, int width, int height, const std::function<bool()>& stopping,
		const std::function<bool(double time, const std::vector<unsigned char>& nv12)>& frame, std::string& error);
}
