#include "muxer.hpp"

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <string>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
}

using namespace crr;

static bool write_test_file(
	const std::string &path, const std::string &container,
	bool include_audio_in_initial_buffer = true)
{
	std::remove(path.c_str());

	Muxer muxer;
	assert(muxer.open(path, container));
	const uint8_t video_extra[] = {
		0x01, 0x64, 0x00, 0x1f, 0xff, 0xe1, 0x00, 0x04,
		0x67, 0x64, 0x00, 0x1f, 0x01, 0x00, 0x02, 0x68, 0xee,
	};
	const uint8_t audio_extra[] = {0x11, 0x90};
	muxer.set_video_extra(video_extra, sizeof(video_extra));
	muxer.set_audio_extra(audio_extra, sizeof(audio_extra));
	std::vector<Packet> packets;
	Packet video;
	video.type = Packet::Type::Video;
	video.pts = 0;
	video.dts = 0;
	video.timebase_num = 1;
	video.timebase_den = 90000;
	video.keyframe = true;
	video.data.assign(64, 0);
	packets.push_back(video);

	Packet audio;
	audio.type = Packet::Type::Audio;
	audio.pts = 0;
	audio.dts = 0;
	audio.timebase_num = 1;
	audio.timebase_den = 48000;
	audio.data.assign(32, 0);
	if (include_audio_in_initial_buffer)
		packets.push_back(audio);

	if (!muxer.initialize_streams(packets, 320, 240, 30, 2, 48000))
	{
		fprintf(stderr, "%s initialize_streams failed: %s\n",
			container.c_str(), muxer.last_error().c_str());
		return false;
	}
	for (int i = 0; i < 30; ++i)
	{
		Packet frame = video;
		frame.pts = i * 3000;
		frame.dts = i * 3000;
		frame.keyframe = i == 0;
		if (!muxer.write(frame))
		{
			fprintf(stderr, "%s video write failed: %s\n",
				container.c_str(), muxer.last_error().c_str());
			return false;
		}
		if (i % 2 == 0)
		{
			Packet sound = audio;
			sound.pts = i * 1024;
			sound.dts = i * 1024;
			if (!muxer.write(sound))
			{
				fprintf(stderr, "%s audio write failed: %s\n",
					container.c_str(), muxer.last_error().c_str());
				return false;
			}
		}
	}
	if (!muxer.finalize())
	{
		fprintf(stderr, "%s finalize failed: %s\n",
			container.c_str(), muxer.last_error().c_str());
		return false;
	}
	assert(std::filesystem::exists(path));
	assert(std::filesystem::file_size(path) > 0);

	AVFormatContext *probe = nullptr;
	assert(avformat_open_input(&probe, path.c_str(), nullptr, nullptr) >= 0);
	assert(avformat_find_stream_info(probe, nullptr) >= 0);
	assert(probe->nb_streams == 2);
	assert(probe->streams[0]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO);
	assert(probe->streams[1]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO);
	avformat_close_input(&probe);

	std::remove(path.c_str());
	return true;
}

static bool reject_unknown_codec(const std::string &path)
{
	std::remove(path.c_str());
	Muxer muxer;
	if (!muxer.open(path, "mkv"))
		return false;
	const bool rejected = !muxer.initialize_streams(
		{}, 320, 240, 30, 2, 48000, "not-an-obs-codec", "aac") &&
		muxer.last_error().find("unsupported encoded codec") !=
			std::string::npos;
	muxer.close();
	std::remove(path.c_str());
	return rejected;
}

int main()
{
	const auto temp = std::filesystem::temp_directory_path();
	if (!write_test_file((temp / "crr-mux-test.mkv").string(), "mkv"))
		return 1;
	if (!write_test_file((temp / "crr-mux-test.mp4").string(), "mp4"))
		return 1;
	if (!write_test_file(
		    (temp / "crr-mux-partial-audio-test.mkv").string(),
		    "mkv", false))
		return 1;
	if (!reject_unknown_codec(
		    (temp / "crr-mux-configured-codec-test.mkv").string()))
		return 1;
	return 0;
}
