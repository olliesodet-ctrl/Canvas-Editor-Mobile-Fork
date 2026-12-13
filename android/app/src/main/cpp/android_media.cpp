#include "android_media.h"

#include <media/NdkImageReader.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>

#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace AndroidMedia
{
	namespace
	{
		constexpr int64_t WAIT_US = 5000;

		// the first track of a file whose type starts with "audio/" or "video/"
		struct Track
		{
			int file{ -1 };
			AMediaExtractor* extractor{};
			AMediaFormat* format{};
			std::string mime;

			bool open(const std::string& path, const char* kind)
			{
				file = ::open(path.c_str(), O_RDONLY);
				struct stat info{};
				if (file < 0 || fstat(file, &info) != 0)
					return false;
				extractor = AMediaExtractor_new();
				if (AMediaExtractor_setDataSourceFd(extractor, file, 0, info.st_size) != AMEDIA_OK)
					return false;
				for (size_t i = 0; i < AMediaExtractor_getTrackCount(extractor); ++i)
				{
					AMediaFormat* candidate = AMediaExtractor_getTrackFormat(extractor, i);
					const char* type = nullptr;
					if (AMediaFormat_getString(candidate, AMEDIAFORMAT_KEY_MIME, &type) && type && std::strncmp(type, kind, std::strlen(kind)) == 0)
					{
						format = candidate;
						mime = type;
						return AMediaExtractor_selectTrack(extractor, i) == AMEDIA_OK;
					}
					AMediaFormat_delete(candidate);
				}
				return false;
			}

			~Track()
			{
				if (format)
					AMediaFormat_delete(format);
				if (extractor)
					AMediaExtractor_delete(extractor);
				if (file >= 0)
					::close(file);
			}
		};

		// hands the decoder the next compressed packet, if it has room
		void feed(Track& track, AMediaCodec* codec, bool& done)
		{
			if (done)
				return;
			const ssize_t index = AMediaCodec_dequeueInputBuffer(codec, WAIT_US);
			if (index < 0)
				return;
			size_t room = 0;
			uint8_t* buffer = AMediaCodec_getInputBuffer(codec, index, &room);
			const ssize_t size = AMediaExtractor_readSampleData(track.extractor, buffer, room);
			if (size < 0)
			{
				done = true;
				AMediaCodec_queueInputBuffer(codec, index, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
				return;
			}
			AMediaCodec_queueInputBuffer(codec, index, 0, size, AMediaExtractor_getSampleTime(track.extractor), 0);
			AMediaExtractor_advance(track.extractor);
		}

		// an image from the video decoder (planes with any layout) as tight NV12
		bool toNV12(AImage* image, int width, int height, std::vector<unsigned char>& out)
		{
			AImageCropRect crop{};
			int32_t imageWidth = 0, imageHeight = 0;
			AImage_getWidth(image, &imageWidth);
			AImage_getHeight(image, &imageHeight);
			if (AImage_getCropRect(image, &crop) != AMEDIA_OK || crop.right <= crop.left || crop.bottom <= crop.top)
				crop = { 0, 0, imageWidth, imageHeight };
			const int x0 = crop.left & ~1, y0 = crop.top & ~1;
			if (imageWidth - x0 < width || imageHeight - y0 < height)
				return false;

			uint8_t* plane[3]{};
			int length = 0;
			int32_t row[3]{}, pixel[3]{};
			for (int i = 0; i < 3; ++i)
				if (AImage_getPlaneData(image, i, &plane[i], &length) != AMEDIA_OK ||
					AImage_getPlaneRowStride(image, i, &row[i]) != AMEDIA_OK || AImage_getPlanePixelStride(image, i, &pixel[i]) != AMEDIA_OK)
					return false;

			out.resize(static_cast<size_t>(width) * height * 3 / 2);
			for (int y = 0; y < height; ++y)
				std::memcpy(&out[static_cast<size_t>(y) * width], plane[0] + static_cast<ptrdiff_t>(y0 + y) * row[0] + x0, width);
			unsigned char* uv = &out[static_cast<size_t>(width) * height];
			for (int y = 0; y < height / 2; ++y)
			{
				const uint8_t* u = plane[1] + static_cast<ptrdiff_t>(y0 / 2 + y) * row[1] + (x0 / 2) * pixel[1];
				const uint8_t* v = plane[2] + static_cast<ptrdiff_t>(y0 / 2 + y) * row[2] + (x0 / 2) * pixel[2];
				for (int x = 0; x < width / 2; ++x)
				{
					*uv++ = u[x * pixel[1]];
					*uv++ = v[x * pixel[2]];
				}
			}
			return true;
		}
	}

	bool decodeAudio(const std::string& file, int16_t*& samples, uint32_t& channels, uint32_t& sampleRate, uint64_t& frames, std::string& error)
	{
		Track track;
		if (!track.open(file, "audio/"))
		{
			error = "Android found no sound it can read in this file";
			return false;
		}
		AMediaCodec* codec = AMediaCodec_createDecoderByType(track.mime.c_str());
		if (!codec || AMediaCodec_configure(codec, track.format, nullptr, nullptr, 0) != AMEDIA_OK || AMediaCodec_start(codec) != AMEDIA_OK)
		{
			if (codec)
				AMediaCodec_delete(codec);
			error = "Android has no decoder for " + track.mime;
			return false;
		}

		int32_t rate = 0, count = 0, encoding = 2;	// 2 = 16-bit, 4 = float
		AMediaFormat_getInt32(track.format, AMEDIAFORMAT_KEY_SAMPLE_RATE, &rate);
		AMediaFormat_getInt32(track.format, AMEDIAFORMAT_KEY_CHANNEL_COUNT, &count);
		std::vector<int16_t> all;
		bool inputDone = false;
		int quiet = 0;	// steps without output, so a stuck decoder cannot hang the app
		while (quiet < 1000)
		{
			feed(track, codec, inputDone);
			AMediaCodecBufferInfo info{};
			const ssize_t index = AMediaCodec_dequeueOutputBuffer(codec, &info, WAIT_US);
			if (index == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED)
			{
				AMediaFormat* format = AMediaCodec_getOutputFormat(codec);
				AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_SAMPLE_RATE, &rate);
				AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_CHANNEL_COUNT, &count);
				AMediaFormat_getInt32(format, "pcm-encoding", &encoding);
				AMediaFormat_delete(format);
				continue;
			}
			if (index < 0)
			{
				++quiet;
				continue;
			}
			quiet = 0;
			size_t room = 0;
			const uint8_t* data = AMediaCodec_getOutputBuffer(codec, index, &room);
			if (data && info.size > 0 && encoding == 4)
			{
				const float* values = reinterpret_cast<const float*>(data + info.offset);
				for (size_t i = 0; i < info.size / sizeof(float); ++i)
					all.push_back(static_cast<int16_t>(std::clamp(values[i], -1.0f, 1.0f) * 32767));
			}
			else if (data && info.size > 0)
			{
				const int16_t* values = reinterpret_cast<const int16_t*>(data + info.offset);
				all.insert(all.end(), values, values + info.size / sizeof(int16_t));
			}
			AMediaCodec_releaseOutputBuffer(codec, index, false);
			if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM)
				break;
		}
		AMediaCodec_stop(codec);
		AMediaCodec_delete(codec);

		if (all.empty() || rate <= 0 || count <= 0)
		{
			error = "Android could not decode the sound";
			return false;
		}
		channels = count;
		sampleRate = rate;
		frames = all.size() / count;
		samples = new int16_t[all.size()];
		std::copy(all.begin(), all.end(), samples);
		return true;
	}

	bool probeVideo(const std::string& file, int& width, int& height, double& duration)
	{
		Track track;
		int32_t w = 0, h = 0;
		int64_t length = 0;
		if (!track.open(file, "video/") || !AMediaFormat_getInt32(track.format, AMEDIAFORMAT_KEY_WIDTH, &w) ||
			!AMediaFormat_getInt32(track.format, AMEDIAFORMAT_KEY_HEIGHT, &h))
			return false;
		if (AMediaFormat_getInt64(track.format, AMEDIAFORMAT_KEY_DURATION, &length))
			duration = length / 1e6;
		width = w;
		height = h;
		return true;
	}

	bool decodeVideo(const std::string& file, double start, int width, int height, const std::function<bool()>& stopping,
		const std::function<bool(double, const std::vector<unsigned char>&)>& frame, std::string& error)
	{
		Track track;
		int32_t w = 0, h = 0;
		if (!track.open(file, "video/"))
		{
			error = "no video stream";
			return false;
		}
		AMediaFormat_getInt32(track.format, AMEDIAFORMAT_KEY_WIDTH, &w);
		AMediaFormat_getInt32(track.format, AMEDIAFORMAT_KEY_HEIGHT, &h);

		AImageReader* reader = nullptr;
		ANativeWindow* window = nullptr;
		AMediaCodec* codec = nullptr;
		bool ok = AImageReader_new(w, h, AIMAGE_FORMAT_YUV_420_888, 4, &reader) == AMEDIA_OK &&
			AImageReader_getWindow(reader, &window) == AMEDIA_OK &&
			(codec = AMediaCodec_createDecoderByType(track.mime.c_str())) != nullptr &&
			AMediaCodec_configure(codec, track.format, window, nullptr, 0) == AMEDIA_OK && AMediaCodec_start(codec) == AMEDIA_OK;
		if (!ok)
			error = "Android could not start a decoder for " + track.mime;
		else
		{
			if (start > 0.0)
				AMediaExtractor_seekTo(track.extractor, static_cast<int64_t>(start * 1e6), AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC);
			std::vector<unsigned char> picture;
			bool inputDone = false;
			int quiet = 0;
			while (!stopping() && quiet < 1000)
			{
				feed(track, codec, inputDone);
				AMediaCodecBufferInfo info{};
				const ssize_t index = AMediaCodec_dequeueOutputBuffer(codec, &info, WAIT_US);
				if (index < 0)
				{
					++quiet;
					continue;
				}
				quiet = 0;
				const double time = info.presentationTimeUs / 1e6;
				const bool end = info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM;
				// pictures well before the wanted time are only needed by the decoder itself
				const bool show = info.size > 0 && time >= start - 0.1;
				AMediaCodec_releaseOutputBuffer(codec, index, show);
				if (show)
				{
					AImage* image = nullptr;
					for (int i = 0; i < 100 && !image && !stopping(); ++i)
						if (AImageReader_acquireNextImage(reader, &image) != AMEDIA_OK)
						{
							image = nullptr;
							usleep(1000);
						}
					if (image)
					{
						const bool converted = toNV12(image, width, height, picture);
						AImage_delete(image);
						if (converted && !frame(time, picture))
							break;
					}
				}
				if (end)
					break;
			}
			AMediaCodec_stop(codec);
		}
		if (codec)
			AMediaCodec_delete(codec);
		if (reader)
			AImageReader_delete(reader);
		return ok;
	}
}
