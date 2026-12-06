#include "muxer.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
#include <libavutil/mathematics.h>
}

#include <filesystem>
#include <cstring>
#include <limits>
#include <sstream>

namespace crr {

Muxer::Muxer() = default;

Muxer::~Muxer()
{
	close();
}

bool Muxer::open(const std::string &path, const std::string &container_format)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (format_context_)
		return false;

	path_ = path;
	error_.clear();
	if (path_.empty())
	{
		error_ = "output path is empty";
		return false;
	}

	std::filesystem::path fs_path(path_);
	if (fs_path.has_parent_path())
		std::filesystem::create_directories(fs_path.parent_path());

	avformat_network_init();
	const char *format_name = container_format.c_str();
	if (container_format == "mkv")
		format_name = "matroska";
	else if (container_format == "hybrid_mp4" ||
		 container_format == "fragmented_mp4")
		format_name = "mp4";
	int ret = avformat_alloc_output_context2(
		&format_context_, nullptr, format_name, path_.c_str());
	if (ret < 0 || !format_context_)
	{
		char errbuf[AV_ERROR_MAX_STRING_SIZE] = {};
		av_strerror(ret, errbuf, sizeof(errbuf));
		error_ = std::string("cannot allocate ") + container_format +
			 " output: " + errbuf;
		return false;
	}

	format_context_->url = av_strdup(path_.c_str());
	ret = avio_open(&format_context_->pb, path_.c_str(), AVIO_FLAG_WRITE);
	if (ret < 0)
	{
		char errbuf[AV_ERROR_MAX_STRING_SIZE] = {};
		av_strerror(ret, errbuf, sizeof(errbuf));
		error_ = std::string("cannot open output file: ") + errbuf;
		avformat_free_context(format_context_);
		format_context_ = nullptr;
		return false;
	}
	return true;
}

void Muxer::set_video_extra(const uint8_t *data, size_t size)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (size == 0)
	{
		video_extra_.clear();
		return;
	}
	video_extra_.assign(data, data + size);
	if (video_stream_)
	{
		av_freep(&video_stream_->codecpar->extradata);
		video_stream_->codecpar->extradata =
			static_cast<uint8_t *>(av_mallocz(size + AV_INPUT_BUFFER_PADDING_SIZE));
		if (video_stream_->codecpar->extradata)
		{
			memcpy(video_stream_->codecpar->extradata, data, size);
			video_stream_->codecpar->extradata_size = static_cast<int>(size);
		}
	}
}

void Muxer::set_audio_extra(const uint8_t *data, size_t size)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (size == 0)
	{
		audio_extra_.clear();
		return;
	}
	audio_extra_.assign(data, data + size);
	if (audio_stream_)
	{
		av_freep(&audio_stream_->codecpar->extradata);
		audio_stream_->codecpar->extradata =
			static_cast<uint8_t *>(av_mallocz(size + AV_INPUT_BUFFER_PADDING_SIZE));
		if (audio_stream_->codecpar->extradata)
		{
			memcpy(audio_stream_->codecpar->extradata, data, size);
			audio_stream_->codecpar->extradata_size = static_cast<int>(size);
		}
	}
}

bool Muxer::initialize_streams(const std::vector<Packet> &packets,
			       int width, int height, int frame_rate,
			       int audio_channels, int audio_sample_rate,
			       const std::string &video_codec,
			       const std::string &audio_codec)
{
	std::lock_guard<std::mutex> lock(mutex_);
	width_ = width > 0 ? width : 1920;
	height_ = height > 0 ? height : 1080;
	frame_rate_ = frame_rate > 0 ? frame_rate : 30;
	audio_channels_ = audio_channels > 0 ? audio_channels : 2;
	audio_sample_rate_ = audio_sample_rate > 0 ? audio_sample_rate : 48000;

	if (!format_context_)
	{
		error_ = "muxer is not open";
		return false;
	}
	const AVCodecDescriptor *video_descriptor =
		avcodec_descriptor_get_by_name(video_codec.c_str());
	const AVCodecDescriptor *audio_descriptor =
		avcodec_descriptor_get_by_name(audio_codec.c_str());
	if (!video_descriptor || !audio_descriptor)
	{
		error_ = "OBS selected an unsupported encoded codec (video: " +
			 video_codec + ", audio: " + audio_codec + ")";
		return false;
	}
	video_codec_id_ = video_descriptor->id;
	audio_codec_id_ = audio_descriptor->id;

	const Packet *first_video = nullptr;
	const Packet *first_audio = nullptr;
	for (const Packet &packet : packets)
	{
		if (packet.type == Packet::Type::Video && !first_video)
			first_video = &packet;
		else if (packet.type == Packet::Type::Audio && !first_audio)
			first_audio = &packet;
	}

	video_stream_ = avformat_new_stream(format_context_, nullptr);
	if (!video_stream_)
	{
		error_ = "cannot create video stream";
		return false;
	}
	video_stream_->id = 0;
	video_stream_->time_base = first_video
		? av_make_q(first_video->timebase_num > 0 ? first_video->timebase_num : 1,
			    first_video->timebase_den > 0 ? first_video->timebase_den : 90000)
		: av_make_q(1, frame_rate_);
	video_stream_->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
	video_stream_->codecpar->codec_id = video_codec_id_;
	video_stream_->codecpar->width = width_;
	video_stream_->codecpar->height = height_;
	video_stream_->codecpar->format = -1;

	audio_stream_ = avformat_new_stream(format_context_, nullptr);
	if (!audio_stream_)
	{
		error_ = "cannot create audio stream";
		return false;
	}
	audio_stream_->id = 1;
	audio_stream_->time_base = first_audio
		? av_make_q(first_audio->timebase_num > 0 ? first_audio->timebase_num : 1,
			    first_audio->timebase_den > 0 ? first_audio->timebase_den : 48000)
		: av_make_q(1, audio_sample_rate_);
	audio_stream_->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
	audio_stream_->codecpar->codec_id = audio_codec_id_;
	audio_stream_->codecpar->ch_layout.nb_channels = audio_channels_;
	audio_stream_->codecpar->sample_rate = audio_sample_rate_;
	audio_stream_->codecpar->format = -1;

	if (video_stream_ && !video_extra_.empty())
	{
		video_stream_->codecpar->extradata =
			static_cast<uint8_t *>(av_mallocz(video_extra_.size() + AV_INPUT_BUFFER_PADDING_SIZE));
		if (video_stream_->codecpar->extradata)
		{
			memcpy(video_stream_->codecpar->extradata, video_extra_.data(), video_extra_.size());
			video_stream_->codecpar->extradata_size = static_cast<int>(video_extra_.size());
		}
	}
	if (audio_stream_ && !audio_extra_.empty())
	{
		audio_stream_->codecpar->extradata =
			static_cast<uint8_t *>(av_mallocz(audio_extra_.size() + AV_INPUT_BUFFER_PADDING_SIZE));
		if (audio_stream_->codecpar->extradata)
		{
			memcpy(audio_stream_->codecpar->extradata, audio_extra_.data(), audio_extra_.size());
			audio_stream_->codecpar->extradata_size = static_cast<int>(audio_extra_.size());
		}
	}

	int ret = avformat_write_header(format_context_, nullptr);
	if (ret < 0)
	{
		char errbuf[AV_ERROR_MAX_STRING_SIZE] = {};
		av_strerror(ret, errbuf, sizeof(errbuf));
		error_ = std::string("cannot write container header: ") + errbuf;
		return false;
	}
	header_written_ = true;
	return true;
}

bool Muxer::ensure_streams(const Packet &packet)
{
	if (!format_context_)
		return false;
	if (packet.type == Packet::Type::Video && !video_stream_)
	{
		video_stream_ = avformat_new_stream(format_context_, nullptr);
		video_stream_->time_base = av_make_q(
			packet.timebase_num > 0 ? packet.timebase_num : 1,
			packet.timebase_den > 0 ? packet.timebase_den : 90000);
		video_stream_->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
		video_stream_->codecpar->codec_id = video_codec_id_;
		video_stream_->codecpar->width = width_;
		video_stream_->codecpar->height = height_;
		video_stream_->codecpar->format = -1;
	}
	if (packet.type == Packet::Type::Audio && !audio_stream_)
	{
		audio_stream_ = avformat_new_stream(format_context_, nullptr);
		audio_stream_->time_base = av_make_q(
			packet.timebase_num > 0 ? packet.timebase_num : 1,
			packet.timebase_den > 0 ? packet.timebase_den : 48000);
		audio_stream_->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
		audio_stream_->codecpar->codec_id = audio_codec_id_;
		audio_stream_->codecpar->ch_layout.nb_channels = audio_channels_;
		audio_stream_->codecpar->sample_rate = audio_sample_rate_;
		audio_stream_->codecpar->format = -1;
	}
	return true;
}

int64_t Muxer::normalize_timestamp(const Packet &packet, AVStream *stream)
{
	int64_t *origin = packet.type == Packet::Type::Video
		? &origin_video_pts_
		: &origin_audio_pts_;
	if (*origin == INT64_MIN)
		*origin = packet.pts;
	const int64_t relative = packet.pts - *origin;
	const int64_t src_num = packet.timebase_num > 0 ? packet.timebase_num : 1;
	const int64_t src_den = packet.timebase_den > 0 ? packet.timebase_den : 90000;
	return av_rescale_q(relative, av_make_q(src_num, src_den), stream->time_base);
}

bool Muxer::write(const Packet &packet)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (!format_context_)
	{
		error_ = "muxer is not open";
		return false;
	}

	if (!ensure_streams(packet))
		return false;
	if (!header_written_)
	{
		int ret = avformat_write_header(format_context_, nullptr);
		if (ret < 0)
		{
			char errbuf[AV_ERROR_MAX_STRING_SIZE] = {};
			av_strerror(ret, errbuf, sizeof(errbuf));
			error_ = std::string("cannot write container header: ") + errbuf;
			return false;
		}
		header_written_ = true;
	}

	AVPacket *av_packet = av_packet_alloc();
	if (!av_packet)
	{
		error_ = "memory allocation failure while creating packet";
		return false;
	}
	if (packet.data.size() > static_cast<size_t>(std::numeric_limits<int>::max()) ||
	    av_new_packet(av_packet, static_cast<int>(packet.data.size())) < 0)
	{
		error_ = "memory allocation failure while copying packet";
		av_packet_free(&av_packet);
		return false;
	}
	memcpy(av_packet->data, packet.data.data(), packet.data.size());

	AVStream *stream = packet.type == Packet::Type::Video
		? video_stream_ : audio_stream_;
	if (!stream)
	{
		error_ = "missing output stream";
		av_packet_free(&av_packet);
		return false;
	}
	av_packet->stream_index = stream->index;
	av_packet->pts = normalize_timestamp(packet, stream);
	av_packet->dts = av_rescale_q(
		packet.dts - (packet.type == Packet::Type::Video
			? (origin_video_dts_ == INT64_MIN
				? (origin_video_dts_ = packet.dts)
				: origin_video_dts_)
			: (origin_audio_dts_ == INT64_MIN
				? (origin_audio_dts_ = packet.dts)
				: origin_audio_dts_)),
		av_make_q(packet.timebase_num > 0 ? packet.timebase_num : 1,
			  packet.timebase_den > 0 ? packet.timebase_den : 90000),
		stream->time_base);
	av_packet->duration = 0;
	av_packet->flags = packet.keyframe ? AV_PKT_FLAG_KEY : 0;

	const int ret = av_interleaved_write_frame(format_context_, av_packet);
	av_packet_free(&av_packet);
	if (ret < 0)
	{
		char errbuf[AV_ERROR_MAX_STRING_SIZE] = {};
		av_strerror(ret, errbuf, sizeof(errbuf));
		error_ = std::string("failed to write packet: ") + errbuf;
		return false;
	}
	return true;
}

bool Muxer::write_all(const std::vector<Packet> &packets)
{
	for (const Packet &packet : packets)
		if (!write(packet))
			return false;
	return true;
}

bool Muxer::finalize()
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (!format_context_)
		return true;

	if (header_written_)
	{
		const int ret = av_write_trailer(format_context_);
		if (ret < 0)
		{
			char errbuf[AV_ERROR_MAX_STRING_SIZE] = {};
			av_strerror(ret, errbuf, sizeof(errbuf));
			error_ = std::string("failed to finalize output container: ") + errbuf;
			close();
			return false;
		}
	}
	close();
	return true;
}

void Muxer::close()
{
	if (format_context_)
	{
		if (format_context_->pb)
			avio_closep(&format_context_->pb);
		avformat_free_context(format_context_);
	}
	format_context_ = nullptr;
	video_stream_ = nullptr;
	audio_stream_ = nullptr;
	header_written_ = false;
	origin_video_pts_ = INT64_MIN;
	origin_audio_pts_ = INT64_MIN;
	origin_video_dts_ = INT64_MIN;
	origin_audio_dts_ = INT64_MIN;
}

bool Muxer::is_open() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return format_context_ != nullptr;
}

const std::string &Muxer::last_error() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return error_;
}

} // namespace crr
