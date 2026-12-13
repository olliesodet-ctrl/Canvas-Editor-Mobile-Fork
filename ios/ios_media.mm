// mobile_media.h on iOS, with AVFoundation.
#import <AVFoundation/AVFoundation.h>

#include <algorithm>
#include <cstring>

#include "mobile_media.h"

namespace MobileMedia
{
	namespace
	{
		AVURLAsset* assetFor(const std::string& file)
		{
			NSString* path = [NSString stringWithUTF8String:file.c_str()];
			return path ? [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:path] options:nil] : nil;
		}

		AVAssetTrack* firstTrack(AVURLAsset* asset, AVMediaType type)
		{
			return [asset tracksWithMediaType:type].firstObject;
		}
	}

	bool decodeAudio(const std::string& file, int16_t*& samples, uint32_t& channels, uint32_t& sampleRate, uint64_t& frames, std::string& error)
	{
		@autoreleasepool
		{
			AVURLAsset* asset = assetFor(file);
			AVAssetTrack* track = firstTrack(asset, AVMediaTypeAudio);
			if (!track)
			{
				error = "iOS found no sound it can read in this file";
				return false;
			}
			double rate = 44100;
			int count = 2;
			CMAudioFormatDescriptionRef description = (__bridge CMAudioFormatDescriptionRef)track.formatDescriptions.firstObject;
			if (description)
				if (const AudioStreamBasicDescription* format = CMAudioFormatDescriptionGetStreamBasicDescription(description))
				{
					rate = format->mSampleRate;
					count = std::clamp<int>(format->mChannelsPerFrame, 1, 2);
				}

			AVAssetReader* reader = [AVAssetReader assetReaderWithAsset:asset error:nil];
			AVAssetReaderTrackOutput* output = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track outputSettings:@{
				AVFormatIDKey : @(kAudioFormatLinearPCM), AVSampleRateKey : @(rate), AVNumberOfChannelsKey : @(count),
				AVLinearPCMBitDepthKey : @16, AVLinearPCMIsFloatKey : @NO, AVLinearPCMIsBigEndianKey : @NO,
				AVLinearPCMIsNonInterleaved : @NO }];
			if (!reader || ![reader canAddOutput:output])
			{
				error = "iOS could not decode the sound";
				return false;
			}
			[reader addOutput:output];
			[reader startReading];

			std::vector<int16_t> all;
			while (CMSampleBufferRef sample = [output copyNextSampleBuffer])
			{
				if (CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample))
				{
					const size_t size = CMBlockBufferGetDataLength(block);
					const size_t before = all.size();
					all.resize(before + size / sizeof(int16_t));
					CMBlockBufferCopyDataBytes(block, 0, (size / sizeof(int16_t)) * sizeof(int16_t), all.data() + before);
				}
				CFRelease(sample);
			}
			if (all.empty())
			{
				error = "iOS could not decode the sound";
				return false;
			}
			channels = count;
			sampleRate = static_cast<uint32_t>(rate);
			frames = all.size() / count;
			samples = new int16_t[all.size()];
			std::copy(all.begin(), all.end(), samples);
			return true;
		}
	}

	bool probeVideo(const std::string& file, int& width, int& height, double& duration)
	{
		@autoreleasepool
		{
			AVURLAsset* asset = assetFor(file);
			AVAssetTrack* track = firstTrack(asset, AVMediaTypeVideo);
			if (!track)
				return false;
			width = static_cast<int>(track.naturalSize.width);
			height = static_cast<int>(track.naturalSize.height);
			duration = CMTimeGetSeconds(asset.duration);
			return width > 0 && height > 0;
		}
	}

	bool decodeVideo(const std::string& file, double start, int width, int height, const std::function<bool()>& stopping,
		const std::function<bool(double, const std::vector<unsigned char>&)>& frame, std::string& error)
	{
		@autoreleasepool
		{
			AVURLAsset* asset = assetFor(file);
			AVAssetTrack* track = firstTrack(asset, AVMediaTypeVideo);
			AVAssetReader* reader = track ? [AVAssetReader assetReaderWithAsset:asset error:nil] : nil;
			if (!reader)
			{
				error = "no video stream";
				return false;
			}
			AVAssetReaderTrackOutput* output = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track outputSettings:@{
				(id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange) }];
			if (![reader canAddOutput:output])
			{
				error = "iOS could not decode the video";
				return false;
			}
			[reader addOutput:output];
			if (start > 0.0)
				reader.timeRange = CMTimeRangeMake(CMTimeMakeWithSeconds(start, 90000), kCMTimePositiveInfinity);
			if (![reader startReading])
			{
				error = "iOS could not decode the video";
				return false;
			}

			std::vector<unsigned char> picture(static_cast<size_t>(width) * height * 3 / 2);
			while (!stopping())
			{
				@autoreleasepool
				{
					CMSampleBufferRef sample = [output copyNextSampleBuffer];
					if (!sample)
						break;
					const double time = CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(sample));
					CVImageBufferRef image = CMSampleBufferGetImageBuffer(sample);
					bool copied = false;
					if (image && static_cast<int>(CVPixelBufferGetWidth(image)) >= width && static_cast<int>(CVPixelBufferGetHeight(image)) >= height)
					{
						CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
						const uint8_t* luma = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(image, 0));
						const uint8_t* chroma = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(image, 1));
						const size_t lumaRow = CVPixelBufferGetBytesPerRowOfPlane(image, 0);
						const size_t chromaRow = CVPixelBufferGetBytesPerRowOfPlane(image, 1);
						for (int y = 0; y < height; ++y)
							std::memcpy(&picture[static_cast<size_t>(y) * width], luma + y * lumaRow, width);
						for (int y = 0; y < height / 2; ++y)
							std::memcpy(&picture[static_cast<size_t>(width) * (height + y)], chroma + y * chromaRow, width);
						CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
						copied = true;
					}
					CFRelease(sample);
					if (copied && !frame(time, picture))
						break;
				}
			}
			[reader cancelReading];
			return true;
		}
	}
}
