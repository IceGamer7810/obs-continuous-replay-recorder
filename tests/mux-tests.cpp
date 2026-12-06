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

int main()
{
	std::string path = (std::filesystem::temp_directory_path() /
			    "crr-mux-test.mkv").string();
	std::remove(path.c_str());

	Muxer muxer;
	assert(muxer.open(path));
	muxer.set_video_extra(nullptr, 0);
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
	packets.push_back(audio);

	assert(muxer.initialize_streams(packets, 320, 240, 30, 2, 48000));
	for (int i = 0; i < 30; ++i)
	{
		Packet frame = video;
		frame.pts = i * 3000;
		frame.dts = i * 3000;
		frame.keyframe = i == 0;
		assert(muxer.write(frame));
		if (i % 2 == 0)
		{
			Packet sound = audio;
			sound.pts = i * 1024;
			sound.dts = i * 1024;
			assert(muxer.write(sound));
		}
	}
	assert(muxer.finalize());
	assert(std::filesystem::exists(path));
	assert(std::filesystem::file_size(path) > 0);

	AVFormatContext *probe = nullptr;
	assert(avformat_open_input(&probe, path.c_str(), nullptr, nullptr) >= 0);
	assert(avformat_find_stream_info(probe, nullptr) >= 0);
	assert(probe->nb_streams >= 1);
	avformat_close_input(&probe);

	std::remove(path.c_str());
	return 0;
}
