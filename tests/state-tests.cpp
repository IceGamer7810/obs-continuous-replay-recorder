#include "recorder-state.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <thread>

using namespace crr;

static Packet make_packet(Packet::Type type, int64_t dts, bool keyframe = false)
{
	Packet packet;
	packet.type = type;
	packet.dts = dts;
	packet.pts = dts;
	packet.timebase_num = 1;
	packet.timebase_den = 1000000000;
	packet.keyframe = keyframe;
	packet.data.assign(128, static_cast<uint8_t>(dts));
	return packet;
}

int main()
{
	// Pre-buffer fill, eviction, and bounds.
	PacketBuffer buffer(100, 4096);
	buffer.set_duration(10.0);
	for (int i = 0; i < 20; ++i)
		buffer.add(make_packet(Packet::Type::Video,
				       i * 1000000000LL, i == 5));
	assert(buffer.packet_count() > 0);
	assert(buffer.packet_count() <= 100);
	assert(buffer.byte_count() <= 4096);

	// State transition and packet append behavior.
	RecorderStateMachine machine(3.0);
	assert(machine.state() == State::Stopped);
	assert(machine.start_buffering());
	assert(machine.state() == State::Buffering);
	machine.buffer().clear();
	machine.buffer().add(make_packet(Packet::Type::Video, 1000, true));
	assert(machine.buffer().has_video_keyframe());
	assert(machine.buffer().buffered_seconds() == 0.0);
	assert(machine.start_recording(2000));
	assert(machine.state() == State::Recording);
	assert(machine.buffer().snapshot().size() == 1);
	assert(machine.stop_recording(4000));
	assert(machine.state() == State::Grace);
	assert(machine.grace_buffer().packet_count() == 0);
	machine.grace_buffer().add(make_packet(Packet::Type::Audio, 3000));
	machine.grace_buffer().add(make_packet(Packet::Type::Audio, 5000));
	assert(machine.grace_buffer().packet_count() == 2);
	assert(machine.resume_recording(5000));
	assert(machine.state() == State::Recording);
	auto grace = machine.take_grace_packets();
	assert(grace.size() == 2);
	assert(machine.grace_buffer().packet_count() == 0);

	// Grace packets are appended once and finalization discards them.
	assert(machine.stop_recording(6000));
	machine.grace_buffer().add(make_packet(Packet::Type::Video, 7000));
	assert(machine.enter_finalizing());
	assert(machine.complete_finalization(true));
	assert(machine.state() == State::Buffering);
	assert(machine.grace_buffer().packet_count() == 0);
	assert(machine.start_recording(8000));
	assert(machine.stop_recording(9000));
	assert(machine.enter_finalizing());
	assert(machine.complete_finalization(false));
	assert(machine.state() == State::Stopped);
	assert(!machine.start_recording(10000));
	assert(machine.start_buffering());
	assert(machine.stop_buffering());
	assert(machine.state() == State::Stopped);

	// Concurrent producer/state transitions remain race-safe.
	PacketBuffer concurrent(4096, 256 * 1024);
	RecorderStateMachine concurrent_machine(1.0);
	std::atomic<bool> done{false};
	std::thread producer([&] {
		for (int i = 0; i < 5000; ++i)
			concurrent.add(make_packet(Packet::Type::Video, i));
		done = true;
	});
	for (int i = 0; i < 1000 && !done; ++i)
	{
		(void)concurrent_machine.state();
		concurrent_machine.buffer().add(make_packet(Packet::Type::Audio, i));
	}
	producer.join();
	assert(concurrent.packet_count() <= 4096);
	assert(concurrent_machine.state() == State::Stopped);

	return 0;
}
