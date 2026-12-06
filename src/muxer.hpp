#pragma once

#include "recorder-state.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

extern "C" {
#include <libavformat/avformat.h>
}

namespace crr {

class Muxer {
public:
	Muxer();
	~Muxer();

	bool open(const std::string &path, const std::string &container_format = "mkv");
	void set_video_extra(const uint8_t *data, size_t size);
	void set_audio_extra(const uint8_t *data, size_t size);
	bool initialize_streams(const std::vector<Packet> &packets,
			       int width, int height, int frame_rate,
			       int audio_channels, int audio_sample_rate,
			       const std::string &video_codec = "h264",
			       const std::string &audio_codec = "aac");
	bool write(const Packet &packet);
	bool write_all(const std::vector<Packet> &packets);
	bool finalize();
	void close();
	bool is_open() const;
	const std::string &last_error() const;

private:
	bool ensure_streams(const Packet &packet);
	int64_t normalize_timestamp(const Packet &packet, AVStream *stream);

	mutable std::mutex mutex_;
	AVFormatContext *format_context_ = nullptr;
	AVStream *video_stream_ = nullptr;
	AVStream *audio_stream_ = nullptr;
	std::string path_;
	std::string error_;
	int width_ = 0;
	int height_ = 0;
	int frame_rate_ = 30;
	int audio_channels_ = 2;
	int audio_sample_rate_ = 48000;
	AVCodecID video_codec_id_ = AV_CODEC_ID_H264;
	AVCodecID audio_codec_id_ = AV_CODEC_ID_AAC;
	std::vector<uint8_t> video_extra_;
	std::vector<uint8_t> audio_extra_;
	bool header_written_ = false;
	int64_t origin_video_pts_ = INT64_MIN;
	int64_t origin_audio_pts_ = INT64_MIN;
	int64_t origin_video_dts_ = INT64_MIN;
	int64_t origin_audio_dts_ = INT64_MIN;
};

} // namespace crr
