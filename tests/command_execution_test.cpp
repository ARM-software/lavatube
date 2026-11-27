#ifdef NDEBUG
#undef NDEBUG
#endif

#include "execute_commands.h"
#include "markings.h"
#include "postprocess.h"
#include "read.h"
#include "read_auto.h"
#include "suballocator.h"
#include "command_execution_compressed_copy.inc"
#include "command_execution_compressed_broadcast.inc"
#include "command_execution_compressed_read.inc"
#include "command_execution_compressed_snapshot.inc"

#include <cassert>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include <deque>
#include <initializer_list>
#include <list>
#include <vector>
#include <csignal>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-function"
#if (__clang_major__ > 12) || (!defined(__llvm__) && defined(__GNUC__))
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#endif
#ifndef __clang__
#pragma GCC diagnostic ignored "-Warray-bounds"
#pragma GCC diagnostic ignored "-Wstringop-overflow"
#endif

static const unsigned char command_execution_compute_spv[] = {
	0x03, 0x02, 0x23, 0x07, 0x00, 0x00, 0x01, 0x00, 0x0b, 0x00, 0x08, 0x00,
	0x17, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x11, 0x00, 0x02, 0x00,
	0x01, 0x00, 0x00, 0x00, 0x0b, 0x00, 0x06, 0x00, 0x01, 0x00, 0x00, 0x00,
	0x47, 0x4c, 0x53, 0x4c, 0x2e, 0x73, 0x74, 0x64, 0x2e, 0x34, 0x35, 0x30,
	0x00, 0x00, 0x00, 0x00, 0x0e, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x01, 0x00, 0x00, 0x00, 0x0f, 0x00, 0x05, 0x00, 0x05, 0x00, 0x00, 0x00,
	0x04, 0x00, 0x00, 0x00, 0x6d, 0x61, 0x69, 0x6e, 0x00, 0x00, 0x00, 0x00,
	0x10, 0x00, 0x06, 0x00, 0x04, 0x00, 0x00, 0x00, 0x11, 0x00, 0x00, 0x00,
	0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
	0x03, 0x00, 0x03, 0x00, 0x02, 0x00, 0x00, 0x00, 0xc2, 0x01, 0x00, 0x00,
	0x05, 0x00, 0x04, 0x00, 0x04, 0x00, 0x00, 0x00, 0x6d, 0x61, 0x69, 0x6e,
	0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x06, 0x00, 0x07, 0x00, 0x00, 0x00,
	0x4f, 0x75, 0x74, 0x70, 0x75, 0x74, 0x42, 0x75, 0x66, 0x66, 0x65, 0x72,
	0x00, 0x00, 0x00, 0x00, 0x06, 0x00, 0x05, 0x00, 0x07, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x76, 0x61, 0x6c, 0x75, 0x65, 0x00, 0x00, 0x00,
	0x05, 0x00, 0x06, 0x00, 0x09, 0x00, 0x00, 0x00, 0x6f, 0x75, 0x74, 0x70,
	0x75, 0x74, 0x5f, 0x62, 0x75, 0x66, 0x66, 0x65, 0x72, 0x00, 0x00, 0x00,
	0x05, 0x00, 0x05, 0x00, 0x0c, 0x00, 0x00, 0x00, 0x49, 0x6e, 0x70, 0x75,
	0x74, 0x42, 0x75, 0x66, 0x66, 0x65, 0x72, 0x00, 0x06, 0x00, 0x05, 0x00,
	0x0c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x76, 0x61, 0x6c, 0x75,
	0x65, 0x00, 0x00, 0x00, 0x05, 0x00, 0x06, 0x00, 0x0e, 0x00, 0x00, 0x00,
	0x69, 0x6e, 0x70, 0x75, 0x74, 0x5f, 0x62, 0x75, 0x66, 0x66, 0x65, 0x72,
	0x00, 0x00, 0x00, 0x00, 0x47, 0x00, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00,
	0x03, 0x00, 0x00, 0x00, 0x48, 0x00, 0x04, 0x00, 0x07, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x19, 0x00, 0x00, 0x00, 0x48, 0x00, 0x05, 0x00,
	0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x23, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x47, 0x00, 0x03, 0x00, 0x09, 0x00, 0x00, 0x00,
	0x19, 0x00, 0x00, 0x00, 0x47, 0x00, 0x04, 0x00, 0x09, 0x00, 0x00, 0x00,
	0x21, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x47, 0x00, 0x04, 0x00,
	0x09, 0x00, 0x00, 0x00, 0x22, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x47, 0x00, 0x03, 0x00, 0x0c, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
	0x48, 0x00, 0x04, 0x00, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x18, 0x00, 0x00, 0x00, 0x48, 0x00, 0x05, 0x00, 0x0c, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x23, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x47, 0x00, 0x03, 0x00, 0x0e, 0x00, 0x00, 0x00, 0x18, 0x00, 0x00, 0x00,
	0x47, 0x00, 0x04, 0x00, 0x0e, 0x00, 0x00, 0x00, 0x21, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x47, 0x00, 0x04, 0x00, 0x0e, 0x00, 0x00, 0x00,
	0x22, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x47, 0x00, 0x04, 0x00,
	0x16, 0x00, 0x00, 0x00, 0x0b, 0x00, 0x00, 0x00, 0x19, 0x00, 0x00, 0x00,
	0x13, 0x00, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x21, 0x00, 0x03, 0x00,
	0x03, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x15, 0x00, 0x04, 0x00,
	0x06, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x1e, 0x00, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00,
	0x20, 0x00, 0x04, 0x00, 0x08, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
	0x07, 0x00, 0x00, 0x00, 0x3b, 0x00, 0x04, 0x00, 0x08, 0x00, 0x00, 0x00,
	0x09, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x15, 0x00, 0x04, 0x00,
	0x0a, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
	0x2b, 0x00, 0x04, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x0b, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x1e, 0x00, 0x03, 0x00, 0x0c, 0x00, 0x00, 0x00,
	0x06, 0x00, 0x00, 0x00, 0x20, 0x00, 0x04, 0x00, 0x0d, 0x00, 0x00, 0x00,
	0x02, 0x00, 0x00, 0x00, 0x0c, 0x00, 0x00, 0x00, 0x3b, 0x00, 0x04, 0x00,
	0x0d, 0x00, 0x00, 0x00, 0x0e, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
	0x20, 0x00, 0x04, 0x00, 0x0f, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
	0x06, 0x00, 0x00, 0x00, 0x2b, 0x00, 0x04, 0x00, 0x06, 0x00, 0x00, 0x00,
	0x12, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x17, 0x00, 0x04, 0x00,
	0x15, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
	0x2c, 0x00, 0x06, 0x00, 0x15, 0x00, 0x00, 0x00, 0x16, 0x00, 0x00, 0x00,
	0x12, 0x00, 0x00, 0x00, 0x12, 0x00, 0x00, 0x00, 0x12, 0x00, 0x00, 0x00,
	0x36, 0x00, 0x05, 0x00, 0x02, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0xf8, 0x00, 0x02, 0x00,
	0x05, 0x00, 0x00, 0x00, 0x41, 0x00, 0x05, 0x00, 0x0f, 0x00, 0x00, 0x00,
	0x10, 0x00, 0x00, 0x00, 0x0e, 0x00, 0x00, 0x00, 0x0b, 0x00, 0x00, 0x00,
	0x3d, 0x00, 0x04, 0x00, 0x06, 0x00, 0x00, 0x00, 0x11, 0x00, 0x00, 0x00,
	0x10, 0x00, 0x00, 0x00, 0x80, 0x00, 0x05, 0x00, 0x06, 0x00, 0x00, 0x00,
	0x13, 0x00, 0x00, 0x00, 0x11, 0x00, 0x00, 0x00, 0x12, 0x00, 0x00, 0x00,
	0x41, 0x00, 0x05, 0x00, 0x0f, 0x00, 0x00, 0x00, 0x14, 0x00, 0x00, 0x00,
	0x09, 0x00, 0x00, 0x00, 0x0b, 0x00, 0x00, 0x00, 0x3e, 0x00, 0x03, 0x00,
	0x14, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00, 0xfd, 0x00, 0x01, 0x00,
	0x38, 0x00, 0x01, 0x00,
};

#include "command_execution_pointer_coverage.inc"
#include "command_execution_dispatch.inc"
#include "command_execution_shaders.inc"
#include "command_execution_bda_composite.inc"

void usage()
{
	printf("command_execution_test %d.%d.%d-" RELTYPE " command line options\n", LAVATUBE_VERSION_MAJOR, LAVATUBE_VERSION_MINOR, LAVATUBE_VERSION_PATCH);
	printf("-h/--help              This help\n");
#ifndef NDEBUG
	printf("-d/--debug level       Set debug level [0,1,2,3]\n");
#endif
	printf("-p/--perf RUNS         Run in performance mode, executing RUNS times\n");
}

static std::vector<uint32_t> shader_code_from_bytes(const unsigned char* data, size_t size)
{
	assert(size % sizeof(uint32_t) == 0);
	std::vector<uint32_t> code(size / sizeof(uint32_t));
	std::memcpy(code.data(), data, size);
	return code;
}

static std::vector<uint32_t> compute_shader_code()
{
	return shader_code_from_bytes(command_execution_compute_spv, sizeof(command_execution_compute_spv));
}

static std::vector<uint32_t> plain_copy_shader_code()
{
	return shader_code_from_bytes(command_execution_plain_copy_spv, command_execution_plain_copy_spv_len);
}

static std::vector<uint32_t> bda_push_read_shader_code()
{
	return shader_code_from_bytes(command_execution_bda_push_read_spv, command_execution_bda_push_read_spv_len);
}

static std::vector<uint32_t> bda_buffer_read_shader_code()
{
	return shader_code_from_bytes(command_execution_bda_buffer_read_spv, command_execution_bda_buffer_read_spv_len);
}

static std::vector<uint32_t> bda_interleave_copy_shader_code()
{
	return shader_code_from_bytes(command_execution_bda_interleave_copy_spv, command_execution_bda_interleave_copy_spv_len);
}

static std::vector<uint32_t> bda_interleave_output_shader_code()
{
	return shader_code_from_bytes(command_execution_bda_interleave_output_spv, command_execution_bda_interleave_output_spv_len);
}

static std::vector<uint32_t> bda_two_store_shader_code()
{
	return shader_code_from_bytes(command_execution_bda_two_store_direct_spv, command_execution_bda_two_store_direct_spv_len);
}

static std::vector<uint32_t> bda_composite_shader_code()
{
	return shader_code_from_bytes(command_execution_bda_composite_spv, command_execution_bda_composite_spv_len);
}

static void execute_null()
{
	trackeddevice device_data;
	device_data.index = 0;

	trackedcmdbuffer cmdbuffer_data;
	cmdbuffer_data.index = 0;

	address_remapper<trackedobject> device_address_remapping;
	address_rewrite_accumulator global_output_rewrite_queue;
	std::deque<descriptor_rewrite> pending_descriptor_rewrites;
	std::vector<descriptor_buffer_payload> descriptor_buffer_payloads;

	command_execution_data data {
		.device_data = device_data,
		.cmdbuffer_data = cmdbuffer_data,
		.device_address_remapping = device_address_remapping,
		.global_output_rewrite_queue = global_output_rewrite_queue,
		.pending_descriptor_rewrites = pending_descriptor_rewrites,
		.descriptor_buffer_payloads = descriptor_buffer_payloads,
	};

	const bool executed = execute_commands(data);
	assert(executed);
	assert(cmdbuffer_data.commands.empty());
	assert(data.stats.commands == 0);
	assert(data.stats.execution_commands == 0);
	assert(global_output_rewrite_queue.empty());
	assert(descriptor_buffer_payloads.empty());
}

static change_source make_source(uint32_t packet)
{
	change_source source;
	source.packet = packet;
	source.frame = 0;
	source.thread = 0;
	source.call_id = VKCMDUPDATEBUFFER;
	return source;
}

static bool same_source(const change_source& a, const change_source& b)
{
	return a.packet == b.packet && a.frame == b.frame && a.thread == b.thread && a.call_id == b.call_id;
}

static void set_storage_buffer_binding(command_execution_data& data, uint32_t set, uint32_t binding, trackedbuffer* buffer_data,
	VkDeviceSize offset, VkDeviceSize size)
{
	command_execution_data::simulator_binding& dst = data.descriptor_sets[VK_PIPELINE_BIND_POINT_COMPUTE][set][binding];
	dst.descriptor_type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	dst.buffers.resize(1);
	dst.buffers[0] = { buffer_data, offset, size };
}

static void init_buffer(uint32_t index, VkDeviceSize size)
{
	trackedbuffer& buffer = VkBuffer_index[index];
	buffer.index = index;
	buffer.parent_device_index = 0;
	buffer.object_type = VK_OBJECT_TYPE_BUFFER;
	buffer.size = size;
	buffer.flags = 0;
	buffer.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	buffer.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	buffer.usage2 = 0;
	buffer.reqs.requirements.size = size;
	buffer.reqs.requirements.alignment = 1;
	buffer.reqs.requirements.memoryTypeBits = 1;
}

static void execute_copy_buffer(bool aliased)
{
	constexpr VkDeviceSize buffer_size = 16;
	constexpr VkDeviceSize src_offset = 2;
	constexpr VkDeviceSize dst_offset = 5;
	constexpr VkDeviceSize copy_size = 4;

	VkBuffer_index.clear();
	VkBuffer_index.resize(aliased ? 3 : 2);
	init_buffer(0, buffer_size);
	init_buffer(1, buffer_size);
	if (aliased)
	{
		// A larger overlapping buffer keeps both smaller buffers in one allocation.
		init_buffer(2, 128);
		for (trackedbuffer& buffer : VkBuffer_index)
		{
			buffer.backing_index = 0;
			buffer.req.size = buffer.size;
		}
		VkBuffer_index[0].offset = 32;
		VkBuffer_index[1].offset = 80;
	}

	std::vector<trackedimage> images;
	std::vector<trackedtensor> tensors;
	std::vector<trackeddatagraphpipelinesession> sessions;
	suballocator allocator;
	allocator.create(VK_NULL_HANDLE, VK_NULL_HANDLE, images, VkBuffer_index, tensors, sessions, 1, false);
	allocator.add_trackedobject(0, 1, VkBuffer_index[0]);
	allocator.add_trackedobject(0, 2, VkBuffer_index[1]);
	if (aliased) allocator.add_trackedobject(0, 3, VkBuffer_index[2]);

	suballoc_location src = allocator.find_buffer_memory(0);
	suballoc_location dst = allocator.find_buffer_memory(1);
	if (aliased)
	{
		assert(src.memory == dst.memory);
		assert(src.offset == 32 && dst.offset == 80);
		std::memset(allocator.find_buffer_memory(2).mapped, 0x5a, 128);
	}
	std::memset(src.mapped, 0, src.size);
	std::memset(dst.mapped, 0, dst.size);
	const char payload[] = { 'l', 'a', 'v', 'a' };
	std::memcpy(src.mapped + src_offset, payload, sizeof(payload));

	const change_source source = make_source(7);
	VkBuffer_index[0].source.register_source(src_offset, copy_size, source);

	trackedcmdbuffer cmdbuffer_data;
	cmdbuffer_data.index = 0;
	trackedcommand command { VKCMDCOPYBUFFER };
	command.data.copy_buffer.src_buffer_index = 0;
	command.data.copy_buffer.dst_buffer_index = 1;
	command.data.copy_buffer.regionCount = 1;
	command.data.copy_buffer.pRegions = static_cast<VkBufferCopy*>(std::malloc(sizeof(VkBufferCopy)));
	assert(command.data.copy_buffer.pRegions);
	command.data.copy_buffer.pRegions[0] = { src_offset, dst_offset, copy_size };
	cmdbuffer_data.commands.push_back(command);

	trackeddevice device_data;
	device_data.index = 0;
	device_data.allocator = &allocator;

	address_remapper<trackedobject> device_address_remapping;
	address_rewrite_accumulator global_output_rewrite_queue;
	std::deque<descriptor_rewrite> pending_descriptor_rewrites;
	std::vector<descriptor_buffer_payload> descriptor_buffer_payloads;

	command_execution_data data {
		.device_data = device_data,
		.cmdbuffer_data = cmdbuffer_data,
		.device_address_remapping = device_address_remapping,
		.global_output_rewrite_queue = global_output_rewrite_queue,
		.pending_descriptor_rewrites = pending_descriptor_rewrites,
		.descriptor_buffer_payloads = descriptor_buffer_payloads,
	};

	const bool executed = execute_commands(data);
	assert(executed);
	assert(std::memcmp(dst.mapped + dst_offset, payload, sizeof(payload)) == 0);
	assert(data.stats.commands == 1);
	assert(data.stats.execution_commands == 0);

	change_source copied_source;
	const bool found_source = VkBuffer_index[1].source.try_get_source(dst_offset, copy_size, copied_source);
	assert(found_source);
	assert(same_source(copied_source, source));
	assert(global_output_rewrite_queue.empty());
	assert(descriptor_buffer_payloads.empty());

	clear_simulator_commands(cmdbuffer_data);
	if (aliased)
	{
		std::vector<char> expected(128, 0x5a);
		std::memset(expected.data() + src.offset, 0, buffer_size);
		std::memset(expected.data() + dst.offset, 0, buffer_size);
		std::memcpy(expected.data() + src.offset + src_offset, payload, sizeof(payload));
		std::memcpy(expected.data() + dst.offset + dst_offset, payload, sizeof(payload));
		assert(std::memcmp(allocator.find_buffer_memory(2).mapped, expected.data(), expected.size()) == 0);

		trackedcommand fill { VKCMDFILLBUFFER };
		fill.source = make_source(8);
		fill.data.fill_buffer.buffer_index = 0;
		fill.data.fill_buffer.offset = 8;
		fill.data.fill_buffer.size = VK_WHOLE_SIZE;
		fill.data.fill_buffer.value = 0x12345678;
		cmdbuffer_data.commands.push_back(fill);

		trackedcommand update { VKCMDUPDATEBUFFER };
		update.source = make_source(9);
		update.data.update_buffer.buffer_index = 1;
		update.data.update_buffer.offset = 12;
		update.data.update_buffer.size = sizeof(payload);
		update.data.update_buffer.values = static_cast<char*>(std::malloc(sizeof(payload)));
		assert(update.data.update_buffer.values);
		std::memcpy(update.data.update_buffer.values, payload, sizeof(payload));
		cmdbuffer_data.commands.push_back(update);

		const bool writes_executed = execute_commands(data);
		assert(writes_executed);
		for (VkDeviceSize offset = 8; offset < buffer_size; offset += sizeof(uint32_t))
		{
			std::memcpy(expected.data() + src.offset + offset, &fill.data.fill_buffer.value, sizeof(uint32_t));
		}
		std::memcpy(expected.data() + dst.offset + 12, payload, sizeof(payload));
		assert(std::memcmp(allocator.find_buffer_memory(2).mapped, expected.data(), expected.size()) == 0);
		const bool found_fill_source = VkBuffer_index[0].source.try_get_source(8, 8, copied_source);
		assert(found_fill_source);
		assert(same_source(copied_source, fill.source));
		const bool found_update_source = VkBuffer_index[1].source.try_get_source(12, sizeof(payload), copied_source);
		assert(found_update_source);
		assert(same_source(copied_source, update.source));
		clear_simulator_commands(cmdbuffer_data);
	}
	allocator.destroy();
}

static uint32_t load_u32(const suballoc_location& loc, VkDeviceSize offset)
{
	uint32_t value = 0;
	std::memcpy(&value, reinterpret_cast<char*>(loc.memory) + offset, sizeof(value));
	return value;
}

static void store_u32(const suballoc_location& loc, VkDeviceSize offset, uint32_t value)
{
	std::memcpy(reinterpret_cast<char*>(loc.memory) + offset, &value, sizeof(value));
}

static void store_device_address(const suballoc_location& loc, VkDeviceSize offset, VkDeviceAddress value)
{
	std::memcpy(reinterpret_cast<char*>(loc.memory) + offset, &value, sizeof(value));
}

static uint32_t add_compute_pipeline(uint64_t unique_index, const std::vector<uint32_t>& code)
{
	const uint32_t pipeline_index = (uint32_t)VkPipeline_index.size();
	VkPipeline_index.resize(pipeline_index + 1);
	trackedpipeline& pipeline = VkPipeline_index[pipeline_index];
	pipeline.index = pipeline_index;
	pipeline.device_index = 0;
	pipeline.type = VK_PIPELINE_BIND_POINT_COMPUTE;
	pipeline.shader_stages.resize(1);
	shader_stage& stage = pipeline.shader_stages[0];
	stage.index = 0;
	stage.unique_index = unique_index;
	stage.device_index = 0;
	stage.flags = 0;
	stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	stage.name = "main";
	stage.code = code;
	stage.enables_device_address = shader_has_device_addresses(stage.code);
	return pipeline_index;
}

static void init_compute_pipeline(uint64_t unique_index, const std::vector<uint32_t>& code)
{
	VkPipeline_index.clear();
	add_compute_pipeline(unique_index, code);
}

static void add_bind_compute_pipeline(trackedcmdbuffer& cmdbuffer_data, uint32_t pipeline_index = 0)
{
	trackedcommand bind_pipeline { VKCMDBINDPIPELINE };
	bind_pipeline.data.bind_pipeline.pipelineBindPoint = VK_PIPELINE_BIND_POINT_COMPUTE;
	bind_pipeline.data.bind_pipeline.pipeline_index = pipeline_index;
	cmdbuffer_data.commands.push_back(bind_pipeline);
}

static void add_bind_descriptorset(trackedcmdbuffer& cmdbuffer_data, uint32_t descriptorset_index)
{
	trackedcommand bind_descriptorset { VKCMDBINDDESCRIPTORSETS };
	bind_descriptorset.data.bind_descriptorsets.pipelineBindPoint = VK_PIPELINE_BIND_POINT_COMPUTE;
	bind_descriptorset.data.bind_descriptorsets.layout = VK_NULL_HANDLE;
	bind_descriptorset.data.bind_descriptorsets.firstSet = 0;
	bind_descriptorset.data.bind_descriptorsets.descriptorSetCount = 1;
	bind_descriptorset.data.bind_descriptorsets.pDescriptorSets = static_cast<uint32_t*>(std::malloc(sizeof(uint32_t)));
	assert(bind_descriptorset.data.bind_descriptorsets.pDescriptorSets);
	bind_descriptorset.data.bind_descriptorsets.pDescriptorSets[0] = descriptorset_index;
	bind_descriptorset.data.bind_descriptorsets.dynamicOffsetCount = 0;
	bind_descriptorset.data.bind_descriptorsets.pDynamicOffsets = nullptr;
	cmdbuffer_data.commands.push_back(bind_descriptorset);
}

static void add_dispatch(trackedcmdbuffer& cmdbuffer_data, const change_source& source)
{
	trackedcommand dispatch { VKCMDDISPATCH };
	dispatch.source = source;
	cmdbuffer_data.commands.push_back(dispatch);
}

constexpr uint32_t compute_shader_input_value = 41;
constexpr uint32_t compute_shader_expected_output = 42;
constexpr VkDeviceSize compute_shader_buffer_size = sizeof(uint32_t);
constexpr VkDeviceSize compute_shader_descriptor_size = 16;
constexpr VkDeviceSize compute_shader_descriptor_buffer_size = 64;

struct compute_shader_fixture
{
	std::vector<trackedimage> images;
	std::vector<trackedtensor> tensors;
	std::vector<trackeddatagraphpipelinesession> sessions;
	suballocator allocator;
	trackeddevice device_data;
	trackedcmdbuffer cmdbuffer_data;
	address_remapper<trackedobject> device_address_remapping;
	address_rewrite_accumulator global_output_rewrite_queue;
	std::deque<descriptor_rewrite> pending_descriptor_rewrites;
	std::vector<descriptor_buffer_payload> descriptor_buffer_payloads;
	command_execution_data data;

	compute_shader_fixture(VkDeviceSize descriptor_buffer_size = compute_shader_descriptor_buffer_size, VkDeviceSize output_buffer_size = compute_shader_buffer_size)
		: data {
			.device_data = device_data,
			.cmdbuffer_data = cmdbuffer_data,
			.device_address_remapping = device_address_remapping,
			.global_output_rewrite_queue = global_output_rewrite_queue,
			.pending_descriptor_rewrites = pending_descriptor_rewrites,
			.descriptor_buffer_payloads = descriptor_buffer_payloads,
		}
	{
		VkBuffer_index.clear();
		VkBuffer_index.resize(3);
		init_buffer(0, compute_shader_buffer_size);
		init_buffer(1, output_buffer_size);
		init_buffer(2, descriptor_buffer_size);
		VkBuffer_index[0].usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
		VkBuffer_index[1].usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
		VkBuffer_index[2].usage |= VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
		VkBuffer_index[2].usage2 |= VK_BUFFER_USAGE_2_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_2_SHADER_DEVICE_ADDRESS_BIT;

		allocator.create(VK_NULL_HANDLE, VK_NULL_HANDLE, images, VkBuffer_index, tensors, sessions, 1, false);
		allocator.add_trackedobject(0, 1, VkBuffer_index[0]);
		allocator.add_trackedobject(0, 2, VkBuffer_index[1]);
		allocator.add_trackedobject(0, 3, VkBuffer_index[2]);

		suballoc_location input = allocator.find_buffer_memory(0);
		suballoc_location output = allocator.find_buffer_memory(1);
		std::memset(input.memory, 0, input.size);
		std::memset(output.memory, 0, output.size);
		store_u32(input, 0, compute_shader_input_value);
		VkBuffer_index[0].source.register_source(0, sizeof(uint32_t), make_source(11));

		init_compute_pipeline(1, compute_shader_code());

		cmdbuffer_data.index = 0;
		add_bind_compute_pipeline(cmdbuffer_data);
		add_dispatch(cmdbuffer_data, make_source(12));

		device_data.index = 0;
		device_data.allocator = &allocator;

		set_storage_buffer_binding(data, 0, 0, &VkBuffer_index[0], 0, compute_shader_buffer_size);
		set_storage_buffer_binding(data, 0, 1, &VkBuffer_index[1], 0, output_buffer_size);
	}

	~compute_shader_fixture()
	{
		clear_simulator_commands(cmdbuffer_data);
		allocator.destroy();
	}

	uint32_t output_value()
	{
		return load_u32(allocator.find_buffer_memory(1), 0);
	}

	shader_stage& stage()
	{
		return VkPipeline_index[0].shader_stages[0];
	}
};

// Copy a descending source sequence into padded slots, then consume every
// pointer in another dispatch. Each slot has a distinct host-write source.
static void execute_compressed_pointer_table(bool snapshot, bool broadcast)
{
	compute_shader_fixture fixture(48, 48);
	const VkDeviceAddress target_address = 0x990000000ull;
	VkBuffer_index[0].capture_device_address = target_address;
	VkBuffer_index[0].device_address = target_address;
	VkBuffer_index[0].usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
	fixture.device_address_remapping.add(target_address, &VkBuffer_index[0]);
	const auto input = fixture.allocator.find_buffer_memory(2);
	const auto output = fixture.allocator.find_buffer_memory(1);
	std::memset(input.mapped, 0xaa, 48);
	std::memset(output.mapped, 0xbb, 48);
	for (uint32_t i = 0; i < 3; ++i)
	{
		std::memcpy(static_cast<char*>(input.mapped) + i * 16, &target_address, sizeof(target_address));
		VkBuffer_index[2].source.register_source(i * 16, 8, make_source(70 + i), 1, 0, VK_OBJECT_TYPE_BUFFER, 2);
	}
	fixture.stage().unique_index = broadcast ? 104 : (snapshot ? 101 : 100);
	fixture.stage().code = broadcast
		? shader_code_from_bytes(command_execution_compressed_broadcast_spv, sizeof(command_execution_compressed_broadcast_spv))
		: shader_code_from_bytes(command_execution_compressed_copy_spv, sizeof(command_execution_compressed_copy_spv));
	fixture.stage().enables_device_address = true;
	if (broadcast)
	{
		fixture.stage().specialization_constants.push_back({ 0, 0, sizeof(target_address) });
		fixture.stage().specialization_data.resize(sizeof(target_address));
		std::memcpy(fixture.stage().specialization_data.data(), &target_address, sizeof(target_address));
		fixture.stage().specialization_sources.register_source(0, sizeof(target_address), make_source(70), 1, 0, VK_OBJECT_TYPE_BUFFER, 2);
		fixture.stage().specialization_sources_valid = true;
	}
	fixture.cmdbuffer_data.commands.back().dispatch.groups = { 3, 1, 1 };
	set_storage_buffer_binding(fixture.data, 0, 0, &VkBuffer_index[2], 0, 48);
	assert(execute_commands(fixture.data));
	for (uint32_t i = 0; i < 3; ++i)
	{
		VkDeviceAddress value = 0;
		std::memcpy(&value, static_cast<char*>(output.mapped) + i * 16, sizeof(value));
		assert(value == target_address);
		assert(reinterpret_cast<unsigned char*>(output.mapped)[i * 16 + 8] == 0xbb);
		change_source source;
		assert(VkBuffer_index[1].source.try_get_source(i * 16, 8, source));
		assert(same_source(source, make_source(broadcast ? 70 : 72 - i)));
	}
	fixture.stage().unique_index = broadcast ? 105 : (snapshot ? 103 : 102);
	fixture.stage().code = snapshot
		? shader_code_from_bytes(command_execution_compressed_snapshot_spv, sizeof(command_execution_compressed_snapshot_spv))
		: shader_code_from_bytes(command_execution_compressed_read_spv, sizeof(command_execution_compressed_read_spv));
	set_storage_buffer_binding(fixture.data, 0, 0, &VkBuffer_index[1], 0, 48);
	assert(execute_commands(fixture.data));
	assert(fixture.global_output_rewrite_queue.size() == (broadcast ? 1 : 3));
	for (const auto& rewrite : fixture.global_output_rewrite_queue)
	{
		assert(rewrite.markings && rewrite.markings->count == 1);
		assert(rewrite.object_index == 2);
		const uint64_t offset = rewrite.markings->pOffsets[0];
		assert(offset == 0 || offset == 16 || offset == 32);
		assert(same_source(rewrite.source, make_source(70 + offset / 16)));
	}
	for (auto& rewrite : fixture.global_output_rewrite_queue) free_marked_offsets(rewrite.markings);
}

static void execute_compute_shader()
{
	compute_shader_fixture fixture;

	const bool executed = execute_commands(fixture.data);
	assert(executed);
	assert(fixture.output_value() == compute_shader_expected_output);
	assert(fixture.stage().calls == 1);
	assert(fixture.data.stats.commands == 2);
	assert(fixture.data.stats.execution_commands == 1);
	assert(fixture.descriptor_buffer_payloads.empty());
}

// Indirect arguments must be read after preceding commands execute, on every submit.
static void execute_compute_dispatch_dimensions(lava_function_id command, bool shader_object = false)
{
	compute_shader_fixture fixture(compute_shader_descriptor_buffer_size, sizeof(double));
	fixture.stage().unique_index = 100 + command;
	fixture.stage().code = shader_code_from_bytes(command_execution_dispatch_spv, sizeof(command_execution_dispatch_spv));
	auto& dispatch = fixture.cmdbuffer_data.commands.back().dispatch;
	dispatch.command = command;
	dispatch.groups = { 2, 3, 4 };
	if (command == VKCMDDISPATCHBASE) dispatch.base = { 5, 6, 7 };
	if (command == VKCMDDISPATCHINDIRECT || command == VKCMDDISPATCHINDIRECT2KHR)
	{
		dispatch.base = {};
		dispatch.groups = {};
		dispatch.buffer_index = 2;
		dispatch.offset = 16;
		VkBuffer_index[2].device_address = 0x100000;
		fixture.device_address_remapping.add(0x100000, &VkBuffer_index[2]);
		dispatch.address = 0x100010;
		trackedcommand update { VKCMDUPDATEBUFFER };
		update.source = make_source(20);
		update.data.update_buffer.buffer_index = 2;
		update.data.update_buffer.offset = 16;
		update.data.update_buffer.size = sizeof(VkDispatchIndirectCommand);
		update.data.update_buffer.values = static_cast<char*>(malloc(sizeof(VkDispatchIndirectCommand)));
		const VkDispatchIndirectCommand groups = { 2, 3, 4 };
		memcpy(update.data.update_buffer.values, &groups, sizeof(groups));
		auto before_dispatch = fixture.cmdbuffer_data.commands.end();
		--before_dispatch;
		fixture.cmdbuffer_data.commands.insert(before_dispatch, update);
	}
	if (shader_object)
	{
		VkShaderEXT_index.resize(1);
		VkShaderEXT_index[0].index = 0;
		VkShaderEXT_index[0].stage = fixture.stage();
		VkShaderEXT_index[0].stage.unique_index += 1000;
		fixture.cmdbuffer_data.commands.front().id = VKCMDBINDSHADERSEXT;
		auto& binding = fixture.cmdbuffer_data.commands.front().data.bind_shaders_ext;
		binding.stageCount = 1;
		binding.shader_types = static_cast<VkShaderStageFlagBits*>(malloc(sizeof(VkShaderStageFlagBits)));
		binding.shader_objects = static_cast<uint32_t*>(malloc(sizeof(uint32_t)));
		binding.shader_types[0] = VK_SHADER_STAGE_COMPUTE_BIT;
		binding.shader_objects[0] = 0;
	}
	const bool executed = execute_commands(fixture.data);
	assert(executed);
	const double expected = command == VKCMDDISPATCHBASE ? 578432.0 : 432.0;
	double actual = 0;
	memcpy(&actual, fixture.allocator.find_buffer_memory(1).mapped, sizeof(actual));
	assert(actual == expected);
	if (command == VKCMDDISPATCHINDIRECT || command == VKCMDDISPATCHINDIRECT2KHR)
	{
		auto update = fixture.cmdbuffer_data.commands.begin();
		++update;
		const VkDispatchIndirectCommand groups = { 7, 8, 9 };
		memcpy(update->data.update_buffer.values, &groups, sizeof(groups));
		const bool repeated_executed = execute_commands(fixture.data);
		assert(repeated_executed);
		const double repeated_expected = 987.0;
		memcpy(&actual, fixture.allocator.find_buffer_memory(1).mapped, sizeof(actual));
		assert(actual == repeated_expected);
	}
}

static void execute_incomplete_pointer_coverage()
{
	constexpr uint32_t slot_count = 65537; // One more than the simulator's enumeration limit.
	compute_shader_fixture fixture(slot_count * sizeof(VkDeviceAddress));
	fixture.stage().unique_index = 2000;
	fixture.stage().code = shader_code_from_bytes(command_execution_pointer_coverage_spv, sizeof(command_execution_pointer_coverage_spv));
	fixture.stage().enables_device_address = true;
	fixture.cmdbuffer_data.commands.back().dispatch.groups = { slot_count, 1, 1 };
	VkBuffer_index[0].device_address = 0x100000;
	fixture.device_address_remapping.add(0x100000, &VkBuffer_index[0]);
	const suballoc_location table = fixture.allocator.find_buffer_memory(2);
	for (uint32_t i = 0; i < slot_count; ++i)
	{
		const VkDeviceAddress address = 0x100000;
		memcpy((std::byte*)table.mapped + i * sizeof(address), &address, sizeof(address));
	}
	VkBuffer_index[2].source.register_source(0, VkBuffer_index[2].size, make_source(21));
	set_storage_buffer_binding(fixture.data, 0, 0, &VkBuffer_index[2], 0, VkBuffer_index[2].size);
	execute_commands(fixture.data);
}

static void execute_zero_compute_dispatch()
{
	compute_shader_fixture fixture;
	fixture.cmdbuffer_data.commands.back().dispatch.groups = { 1, 0, 1 };
	const bool executed = execute_commands(fixture.data);
	assert(executed);
	assert(fixture.output_value() == 0);
	assert(fixture.stage().calls == 0);
}

static void execute_secondary_command_buffer()
{
	VkPipeline_index.clear();
	VkPipeline_index.resize(1);
	VkPipeline_index[0].index = 0;
	VkPipeline_index[0].type = VK_PIPELINE_BIND_POINT_DATA_GRAPH_ARM;
	VkPipeline_index[0].shader_stages.resize(1);
	VkPipeline_index[0].shader_stages[0].stage = VK_SHADER_STAGE_COMPUTE_BIT;

	VkDataGraphPipelineSessionARM_index.clear();
	VkDataGraphPipelineSessionARM_index.resize(1);
	VkDataGraphPipelineSessionARM_index[0].pipeline_index = 0;

	VkCommandBuffer_index.clear();
	VkCommandBuffer_index.resize(2);
	trackedcmdbuffer& primary = VkCommandBuffer_index[0];
	primary.index = 0;
	trackedcmdbuffer& secondary = VkCommandBuffer_index[1];
	secondary.index = 1;

	trackedcommand bind_pipeline { VKCMDBINDPIPELINE };
	bind_pipeline.data.bind_pipeline.pipelineBindPoint = VK_PIPELINE_BIND_POINT_DATA_GRAPH_ARM;
	bind_pipeline.data.bind_pipeline.pipeline_index = 0;
	secondary.commands.push_back(bind_pipeline);
	trackedcommand dispatch { VKCMDDISPATCHDATAGRAPHARM };
	dispatch.data.dispatch_data_graph.session_index = 0;
	secondary.commands.push_back(dispatch);

	trackedcommand execute_secondary { VKCMDEXECUTECOMMANDS };
	execute_secondary.data.execute_commands.commandBufferCount = 1;
	execute_secondary.data.execute_commands.command_buffer_indices = static_cast<uint32_t*>(malloc(sizeof(uint32_t)));
	assert(execute_secondary.data.execute_commands.command_buffer_indices);
	execute_secondary.data.execute_commands.command_buffer_indices[0] = 1;
	primary.commands.push_back(execute_secondary);

	trackeddevice device_data;
	address_remapper<trackedobject> device_address_remapping;
	address_rewrite_accumulator global_output_rewrite_queue;
	std::deque<descriptor_rewrite> pending_descriptor_rewrites;
	std::vector<descriptor_buffer_payload> descriptor_buffer_payloads;
	command_execution_data data {
		.device_data = device_data,
		.cmdbuffer_data = primary,
		.device_address_remapping = device_address_remapping,
		.global_output_rewrite_queue = global_output_rewrite_queue,
		.pending_descriptor_rewrites = pending_descriptor_rewrites,
		.descriptor_buffer_payloads = descriptor_buffer_payloads,
	};

	assert(execute_commands(data));
	assert(VkPipeline_index[0].shader_stages[0].calls == 1);
	assert(data.stats.commands == 3);
	assert(data.stats.execution_commands == 1);
	assert(primary.commands.size() == 1);
	assert(secondary.commands.size() == 2);

	assert(execute_commands(data));
	assert(VkPipeline_index[0].shader_stages[0].calls == 2);
	assert(data.stats.commands == 6);
	assert(data.stats.execution_commands == 2);

	clear_simulator_commands(primary);
	clear_simulator_commands(secondary);
	VkCommandBuffer_index.clear();
	VkDataGraphPipelineSessionARM_index.clear();
	VkPipeline_index.clear();
}

static descriptor_rewrite make_buffer_descriptor_rewrite(VkDescriptorType type, const std::vector<uint8_t>& bytes,
	VkDeviceAddress address, VkDeviceSize range)
{
	descriptor_rewrite rewrite;
	rewrite.type = type;
	rewrite.capture_bytes = bytes;
	rewrite.bytes = bytes;
	rewrite.source = make_source(13);
	rewrite.has_buffer_address_info = true;
	rewrite.buffer_address = address;
	rewrite.buffer_range = range;
	return rewrite;
}

static void track_descriptor_set_layout_size()
{
	lava_reader parent;
	const char packet = 0;
	lava_file_reader reader(&parent, &packet, sizeof(packet), int(0), uint32_t(0), uint32_t(0), uint8_t(0));
	callback_context cb { reader };
	const VkDescriptorSetLayout layout = (VkDescriptorSetLayout)(uintptr_t)1;
	index_to_VkDescriptorSetLayout.clear();
	index_to_VkDescriptorSetLayout.resize(1);
	index_to_VkDescriptorSetLayout.set(0, layout);
	VkDescriptorSetLayout_index.clear();
	VkDescriptorSetLayout_index.resize(1);
	VkDeviceSize layout_size = 4096;
	postprocess_vkGetDescriptorSetLayoutSizeEXT(cb, VK_NULL_HANDLE, layout, &layout_size);
	assert(VkDescriptorSetLayout_index[0].size == layout_size);
	index_to_VkDescriptorSetLayout.clear();
	VkDescriptorSetLayout_index.clear();
}

static void add_descriptor_buffer_commands(trackedcmdbuffer& cmdbuffer_data, VkDeviceAddress descriptor_buffer_address,
	VkPipelineLayout pipeline_layout)
{
	trackedcommand bind_descriptor_buffer { VKCMDBINDDESCRIPTORBUFFERSEXT };
	bind_descriptor_buffer.data.bind_descriptor_buffers_ext.bufferCount = 1;
	bind_descriptor_buffer.data.bind_descriptor_buffers_ext.addresses = (VkDeviceAddress*)malloc(sizeof(VkDeviceAddress));
	bind_descriptor_buffer.data.bind_descriptor_buffers_ext.usages = (VkBufferUsageFlags*)malloc(sizeof(VkBufferUsageFlags));
	assert(bind_descriptor_buffer.data.bind_descriptor_buffers_ext.addresses);
	assert(bind_descriptor_buffer.data.bind_descriptor_buffers_ext.usages);
	bind_descriptor_buffer.data.bind_descriptor_buffers_ext.addresses[0] = descriptor_buffer_address;
	bind_descriptor_buffer.data.bind_descriptor_buffers_ext.usages[0] = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT;
	cmdbuffer_data.commands.push_back(bind_descriptor_buffer);

	trackedcommand set_descriptor_buffer_offset { VKCMDSETDESCRIPTORBUFFEROFFSETSEXT };
	set_descriptor_buffer_offset.data.set_descriptor_buffer_offsets_ext.pipelineBindPoint = VK_PIPELINE_BIND_POINT_COMPUTE;
	set_descriptor_buffer_offset.data.set_descriptor_buffer_offsets_ext.layout = pipeline_layout;
	set_descriptor_buffer_offset.data.set_descriptor_buffer_offsets_ext.firstSet = 0;
	set_descriptor_buffer_offset.data.set_descriptor_buffer_offsets_ext.setCount = 1;
	set_descriptor_buffer_offset.data.set_descriptor_buffer_offsets_ext.pBufferIndices = (uint32_t*)malloc(sizeof(uint32_t));
	set_descriptor_buffer_offset.data.set_descriptor_buffer_offsets_ext.pOffsets = (VkDeviceSize*)malloc(sizeof(VkDeviceSize));
	assert(set_descriptor_buffer_offset.data.set_descriptor_buffer_offsets_ext.pBufferIndices);
	assert(set_descriptor_buffer_offset.data.set_descriptor_buffer_offsets_ext.pOffsets);
	set_descriptor_buffer_offset.data.set_descriptor_buffer_offsets_ext.pBufferIndices[0] = 0;
	set_descriptor_buffer_offset.data.set_descriptor_buffer_offsets_ext.pOffsets[0] = 0;
	cmdbuffer_data.commands.push_back(set_descriptor_buffer_offset);
}

static void execute_compute_shader_mutable_descriptor_buffer()
{
	constexpr VkDeviceAddress input_address = 0x100000;
	constexpr VkDeviceAddress output_address = 0x200000;
	constexpr VkDeviceAddress descriptor_buffer_address = 0x300000;
	constexpr VkDeviceSize descriptor_size = compute_shader_descriptor_size;
	compute_shader_fixture fixture;
	fixture.data.descriptor_sets.clear();

	VkBuffer_index[0].device_address = input_address;
	VkBuffer_index[1].device_address = output_address;
	VkBuffer_index[2].device_address = descriptor_buffer_address;
	fixture.device_address_remapping.add(input_address, &VkBuffer_index[0]);
	fixture.device_address_remapping.add(output_address, &VkBuffer_index[1]);
	fixture.device_address_remapping.add(descriptor_buffer_address, &VkBuffer_index[2]);

	std::vector<uint8_t> input_descriptor(descriptor_size, 0x11);
	std::vector<uint8_t> output_descriptor(descriptor_size, 0x22);
	suballoc_location descriptor_buffer = fixture.allocator.find_buffer_memory(2);
	memcpy(descriptor_buffer.memory, input_descriptor.data(), input_descriptor.size());
	memcpy(reinterpret_cast<char*>(descriptor_buffer.memory) + descriptor_size, output_descriptor.data(), output_descriptor.size());
	fixture.pending_descriptor_rewrites.push_back(make_buffer_descriptor_rewrite(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
		input_descriptor, input_address, compute_shader_buffer_size));
	fixture.pending_descriptor_rewrites.push_back(make_buffer_descriptor_rewrite(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		input_descriptor, input_address, compute_shader_buffer_size));
	fixture.pending_descriptor_rewrites.push_back(make_buffer_descriptor_rewrite(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		output_descriptor, output_address, compute_shader_buffer_size));

	const VkDescriptorSetLayout set_layout = (VkDescriptorSetLayout)(uintptr_t)1;
	const VkPipelineLayout pipeline_layout = (VkPipelineLayout)(uintptr_t)1;
	VkDescriptorSetLayout_index.clear();
	VkDescriptorSetLayout_index.resize(1);
	VkDescriptorSetLayout_index[0].binding_types[0] = VK_DESCRIPTOR_TYPE_MUTABLE_EXT;
	VkDescriptorSetLayout_index[0].binding_types[1] = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	VkDescriptorSetLayout_index[0].binding_counts[0] = 1;
	VkDescriptorSetLayout_index[0].binding_counts[1] = 1;
	VkDescriptorSetLayout_index[0].offsets[0] = 0;
	VkDescriptorSetLayout_index[0].offsets[1] = descriptor_size;
	index_to_VkDescriptorSetLayout.clear();
	index_to_VkDescriptorSetLayout.resize(1);
	index_to_VkDescriptorSetLayout.set(0, set_layout);

	VkPipelineLayout_index.clear();
	VkPipelineLayout_index.resize(1);
	VkPipelineLayout_index[0].layouts.push_back(set_layout);
	VkPipelineLayout_index[0].layout_indices.push_back(0);
	index_to_VkPipelineLayout.clear();
	index_to_VkPipelineLayout.resize(1);
	index_to_VkPipelineLayout.set(0, pipeline_layout);

	clear_simulator_commands(fixture.cmdbuffer_data);
	add_bind_compute_pipeline(fixture.cmdbuffer_data);
	add_descriptor_buffer_commands(fixture.cmdbuffer_data, descriptor_buffer_address, pipeline_layout);
	add_dispatch(fixture.cmdbuffer_data, make_source(12));

	const bool executed = execute_commands(fixture.data);
	assert(executed);
	assert(fixture.output_value() == compute_shader_expected_output);
	assert(fixture.stage().calls == 1);
	assert(fixture.data.stats.commands == 4);
	assert(fixture.data.stats.execution_commands == 1);
	assert(fixture.descriptor_buffer_payloads.size() == 2);
	assert(fixture.descriptor_buffer_payloads[0].type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
	assert(fixture.descriptor_buffer_payloads[1].type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);

	index_to_VkPipelineLayout.clear();
	index_to_VkDescriptorSetLayout.clear();
	VkPipelineLayout_index.clear();
	VkDescriptorSetLayout_index.clear();
}

static void execute_compute_shader_descriptor_buffer_array()
{
	constexpr VkDeviceAddress first_address = 0x100000;
	constexpr VkDeviceAddress second_address = 0x200000;
	constexpr VkDeviceAddress descriptor_buffer_address = 0x300000;
	constexpr VkDeviceSize descriptor_size = compute_shader_descriptor_size;
	compute_shader_fixture fixture;
	fixture.data.descriptor_sets.clear();

	VkBuffer_index[0].device_address = first_address;
	VkBuffer_index[1].device_address = second_address;
	VkBuffer_index[2].device_address = descriptor_buffer_address;
	fixture.device_address_remapping.add(first_address, &VkBuffer_index[0]);
	fixture.device_address_remapping.add(second_address, &VkBuffer_index[1]);
	fixture.device_address_remapping.add(descriptor_buffer_address, &VkBuffer_index[2]);

	std::vector<uint8_t> first_descriptor(descriptor_size, 0x33);
	std::vector<uint8_t> second_descriptor(descriptor_size, 0x44);
	suballoc_location descriptor_buffer = fixture.allocator.find_buffer_memory(2);
	memcpy(descriptor_buffer.memory, first_descriptor.data(), first_descriptor.size());
	memcpy(reinterpret_cast<char*>(descriptor_buffer.memory) + descriptor_size, second_descriptor.data(), second_descriptor.size());
	fixture.pending_descriptor_rewrites.push_back(make_buffer_descriptor_rewrite(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		first_descriptor, first_address, compute_shader_buffer_size));
	fixture.pending_descriptor_rewrites.push_back(make_buffer_descriptor_rewrite(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		second_descriptor, second_address, compute_shader_buffer_size));

	const VkDescriptorSetLayout set_layout = (VkDescriptorSetLayout)(uintptr_t)1;
	const VkPipelineLayout pipeline_layout = (VkPipelineLayout)(uintptr_t)1;
	VkDescriptorSetLayout_index.clear();
	VkDescriptorSetLayout_index.resize(1);
	VkDescriptorSetLayout_index[0].size = compute_shader_descriptor_buffer_size;
	VkDescriptorSetLayout_index[0].binding_types[0] = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	VkDescriptorSetLayout_index[0].binding_counts[0] = 2;
	VkDescriptorSetLayout_index[0].offsets[0] = 0;
	index_to_VkDescriptorSetLayout.clear();
	index_to_VkDescriptorSetLayout.resize(1);
	index_to_VkDescriptorSetLayout.set(0, set_layout);

	VkPipelineLayout_index.clear();
	VkPipelineLayout_index.resize(1);
	VkPipelineLayout_index[0].layouts.push_back(set_layout);
	VkPipelineLayout_index[0].layout_indices.push_back(0);
	index_to_VkPipelineLayout.clear();
	index_to_VkPipelineLayout.resize(1);
	index_to_VkPipelineLayout.set(0, pipeline_layout);

	clear_simulator_commands(fixture.cmdbuffer_data);
	add_descriptor_buffer_commands(fixture.cmdbuffer_data, descriptor_buffer_address, pipeline_layout);

	const bool executed = execute_commands(fixture.data);
	assert(executed);
	const auto& binding = fixture.data.descriptor_sets.at(VK_PIPELINE_BIND_POINT_COMPUTE).at(0).at(0);
	assert(binding.descriptor_type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
	assert(!binding.descriptor_buffer_backed);
	assert(binding.buffers.size() == 2);
	assert(binding.buffers[0].buffer_data == &VkBuffer_index[0]);
	assert(binding.buffers[1].buffer_data == &VkBuffer_index[1]);
	assert(fixture.data.stats.commands == 2);
	assert(fixture.data.stats.execution_commands == 0);
	assert(fixture.descriptor_buffer_payloads.size() == 2);

	index_to_VkPipelineLayout.clear();
	index_to_VkDescriptorSetLayout.clear();
	VkPipelineLayout_index.clear();
	VkDescriptorSetLayout_index.clear();
}

static void execute_compute_shader_mixed_mutable_descriptor_buffer_array()
{
	constexpr VkDeviceAddress first_address = 0x100000;
	constexpr VkDeviceAddress second_address = 0x200000;
	constexpr VkDeviceAddress descriptor_buffer_address = 0x300000;
	compute_shader_fixture fixture;
	fixture.data.descriptor_sets.clear();

	VkBuffer_index[0].device_address = first_address;
	VkBuffer_index[1].device_address = second_address;
	VkBuffer_index[2].device_address = descriptor_buffer_address;
	fixture.device_address_remapping.add(first_address, &VkBuffer_index[0]);
	fixture.device_address_remapping.add(second_address, &VkBuffer_index[1]);
	fixture.device_address_remapping.add(descriptor_buffer_address, &VkBuffer_index[2]);

	std::vector<uint8_t> first_descriptor(compute_shader_descriptor_size, 0x51);
	std::vector<uint8_t> second_descriptor(compute_shader_descriptor_size, 0x52);
	suballoc_location descriptor_buffer = fixture.allocator.find_buffer_memory(2);
	memcpy(descriptor_buffer.memory, first_descriptor.data(), first_descriptor.size());
	memcpy(reinterpret_cast<char*>(descriptor_buffer.memory) + compute_shader_descriptor_size,
		second_descriptor.data(), second_descriptor.size());
	fixture.pending_descriptor_rewrites.push_back(make_buffer_descriptor_rewrite(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
		first_descriptor, first_address, compute_shader_buffer_size));
	fixture.pending_descriptor_rewrites.push_back(make_buffer_descriptor_rewrite(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		second_descriptor, second_address, compute_shader_buffer_size));

	const VkDescriptorSetLayout set_layout = (VkDescriptorSetLayout)(uintptr_t)1;
	const VkPipelineLayout pipeline_layout = (VkPipelineLayout)(uintptr_t)1;
	VkDescriptorSetLayout_index.clear();
	VkDescriptorSetLayout_index.resize(1);
	VkDescriptorSetLayout_index[0].size = compute_shader_descriptor_size * 2;
	VkDescriptorSetLayout_index[0].binding_types[0] = VK_DESCRIPTOR_TYPE_MUTABLE_EXT;
	VkDescriptorSetLayout_index[0].binding_counts[0] = 2;
	VkDescriptorSetLayout_index[0].offsets[0] = 0;
	index_to_VkDescriptorSetLayout.clear();
	index_to_VkDescriptorSetLayout.resize(1);
	index_to_VkDescriptorSetLayout.set(0, set_layout);

	VkPipelineLayout_index.clear();
	VkPipelineLayout_index.resize(1);
	VkPipelineLayout_index[0].layouts.push_back(set_layout);
	VkPipelineLayout_index[0].layout_indices.push_back(0);
	index_to_VkPipelineLayout.clear();
	index_to_VkPipelineLayout.resize(1);
	index_to_VkPipelineLayout.set(0, pipeline_layout);

	clear_simulator_commands(fixture.cmdbuffer_data);
	add_descriptor_buffer_commands(fixture.cmdbuffer_data, descriptor_buffer_address, pipeline_layout);

	const bool executed = execute_commands(fixture.data);
	assert(executed);
	const auto& binding = fixture.data.descriptor_sets.at(VK_PIPELINE_BIND_POINT_COMPUTE).at(0).at(0);
	assert(!binding.descriptor_buffer_backed);
	assert(binding.buffers.size() == 2);
	assert(binding.buffers[0].buffer_data == &VkBuffer_index[0]);
	assert(binding.buffers[1].buffer_data == &VkBuffer_index[1]);
	assert(fixture.descriptor_buffer_payloads.size() == 2);
	assert(fixture.descriptor_buffer_payloads[0].type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
	assert(fixture.descriptor_buffer_payloads[1].type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);

	index_to_VkPipelineLayout.clear();
	index_to_VkDescriptorSetLayout.clear();
	VkPipelineLayout_index.clear();
	VkDescriptorSetLayout_index.clear();
}

static void execute_compute_shader_mutable_descriptor_buffer_array_boundary()
{
	constexpr VkDeviceAddress first_address = 0x100000;
	constexpr VkDeviceAddress second_address = 0x200000;
	constexpr VkDeviceAddress descriptor_buffer_address = 0x300000;
	compute_shader_fixture fixture;
	fixture.data.descriptor_sets.clear();

	VkBuffer_index[0].device_address = first_address;
	VkBuffer_index[1].device_address = second_address;
	VkBuffer_index[2].device_address = descriptor_buffer_address;
	fixture.device_address_remapping.add(first_address, &VkBuffer_index[0]);
	fixture.device_address_remapping.add(second_address, &VkBuffer_index[1]);
	fixture.device_address_remapping.add(descriptor_buffer_address, &VkBuffer_index[2]);

	std::vector<uint8_t> first_descriptor(compute_shader_descriptor_size, 0x61);
	std::vector<uint8_t> second_descriptor(compute_shader_descriptor_size, 0x62);
	suballoc_location descriptor_buffer = fixture.allocator.find_buffer_memory(2);
	memcpy(descriptor_buffer.memory, first_descriptor.data(), first_descriptor.size());
	memcpy(reinterpret_cast<char*>(descriptor_buffer.memory) + compute_shader_descriptor_size,
		second_descriptor.data(), second_descriptor.size());
	memcpy(reinterpret_cast<char*>(descriptor_buffer.memory) + compute_shader_descriptor_size * 2,
		first_descriptor.data(), first_descriptor.size());
	fixture.pending_descriptor_rewrites.push_back(make_buffer_descriptor_rewrite(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		first_descriptor, first_address, compute_shader_buffer_size));
	fixture.pending_descriptor_rewrites.push_back(make_buffer_descriptor_rewrite(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		second_descriptor, second_address, compute_shader_buffer_size));

	const VkDescriptorSetLayout set_layout = (VkDescriptorSetLayout)(uintptr_t)1;
	const VkPipelineLayout pipeline_layout = (VkPipelineLayout)(uintptr_t)1;
	VkDescriptorSetLayout_index.clear();
	VkDescriptorSetLayout_index.resize(1);
	VkDescriptorSetLayout_index[0].size = compute_shader_descriptor_size * 3;
	VkDescriptorSetLayout_index[0].binding_types[0] = VK_DESCRIPTOR_TYPE_MUTABLE_EXT;
	VkDescriptorSetLayout_index[0].binding_types[1] = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	VkDescriptorSetLayout_index[0].binding_counts[0] = 2;
	VkDescriptorSetLayout_index[0].binding_counts[1] = 1;
	VkDescriptorSetLayout_index[0].offsets[0] = 0;
	VkDescriptorSetLayout_index[0].offsets[1] = compute_shader_descriptor_size * 2;
	index_to_VkDescriptorSetLayout.clear();
	index_to_VkDescriptorSetLayout.resize(1);
	index_to_VkDescriptorSetLayout.set(0, set_layout);

	VkPipelineLayout_index.clear();
	VkPipelineLayout_index.resize(1);
	VkPipelineLayout_index[0].layouts.push_back(set_layout);
	VkPipelineLayout_index[0].layout_indices.push_back(0);
	index_to_VkPipelineLayout.clear();
	index_to_VkPipelineLayout.resize(1);
	index_to_VkPipelineLayout.set(0, pipeline_layout);

	clear_simulator_commands(fixture.cmdbuffer_data);
	add_descriptor_buffer_commands(fixture.cmdbuffer_data, descriptor_buffer_address, pipeline_layout);

	const bool executed = execute_commands(fixture.data);
	assert(executed);
	const auto& binding = fixture.data.descriptor_sets.at(VK_PIPELINE_BIND_POINT_COMPUTE).at(0).at(0);
	assert(!binding.descriptor_buffer_backed);
	assert(binding.buffers.size() == 2);
	assert(binding.buffers[0].buffer_data == &VkBuffer_index[0]);
	assert(binding.buffers[1].buffer_data == &VkBuffer_index[1]);

	index_to_VkPipelineLayout.clear();
	index_to_VkDescriptorSetLayout.clear();
	VkPipelineLayout_index.clear();
	VkDescriptorSetLayout_index.clear();
}

static void execute_compute_shader_descriptor_buffer_array_fallback()
{
	constexpr VkDeviceAddress first_address = 0x100000;
	constexpr VkDeviceAddress descriptor_buffer_address = 0x300000;
	compute_shader_fixture fixture;
	fixture.data.descriptor_sets.clear();

	VkBuffer_index[0].device_address = first_address;
	VkBuffer_index[2].device_address = descriptor_buffer_address;
	fixture.device_address_remapping.add(first_address, &VkBuffer_index[0]);
	fixture.device_address_remapping.add(descriptor_buffer_address, &VkBuffer_index[2]);

	std::vector<uint8_t> known_descriptor(compute_shader_descriptor_size, 0x71);
	std::vector<uint8_t> unknown_descriptor(compute_shader_descriptor_size, 0x72);
	suballoc_location descriptor_buffer = fixture.allocator.find_buffer_memory(2);
	memcpy(descriptor_buffer.memory, known_descriptor.data(), known_descriptor.size());
	memcpy(reinterpret_cast<char*>(descriptor_buffer.memory) + compute_shader_descriptor_size,
		known_descriptor.data(), known_descriptor.size());
	memcpy(reinterpret_cast<char*>(descriptor_buffer.memory) + compute_shader_descriptor_size * 2,
		unknown_descriptor.data(), unknown_descriptor.size());
	fixture.pending_descriptor_rewrites.push_back(make_buffer_descriptor_rewrite(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		known_descriptor, first_address, compute_shader_buffer_size));

	const VkDescriptorSetLayout set_layout = (VkDescriptorSetLayout)(uintptr_t)1;
	const VkPipelineLayout pipeline_layout = (VkPipelineLayout)(uintptr_t)1;
	VkDescriptorSetLayout_index.clear();
	VkDescriptorSetLayout_index.resize(1);
	VkDescriptorSetLayout_index[0].size = compute_shader_descriptor_size * 3;
	VkDescriptorSetLayout_index[0].binding_types[0] = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	VkDescriptorSetLayout_index[0].binding_counts[0] = 2;
	VkDescriptorSetLayout_index[0].offsets[0] = compute_shader_descriptor_size;
	index_to_VkDescriptorSetLayout.clear();
	index_to_VkDescriptorSetLayout.resize(1);
	index_to_VkDescriptorSetLayout.set(0, set_layout);

	VkPipelineLayout_index.clear();
	VkPipelineLayout_index.resize(1);
	VkPipelineLayout_index[0].layouts.push_back(set_layout);
	VkPipelineLayout_index[0].layout_indices.push_back(0);
	index_to_VkPipelineLayout.clear();
	index_to_VkPipelineLayout.resize(1);
	index_to_VkPipelineLayout.set(0, pipeline_layout);

	clear_simulator_commands(fixture.cmdbuffer_data);
	add_descriptor_buffer_commands(fixture.cmdbuffer_data, descriptor_buffer_address, pipeline_layout);

	const bool executed = execute_commands(fixture.data);
	assert(executed);
	const auto& binding = fixture.data.descriptor_sets.at(VK_PIPELINE_BIND_POINT_COMPUTE).at(0).at(0);
	assert(binding.descriptor_buffer_backed);
	assert(fixture.descriptor_buffer_payloads.size() == 1);
	assert(fixture.descriptor_buffer_payloads[0].offset == compute_shader_descriptor_size);

	index_to_VkPipelineLayout.clear();
	index_to_VkDescriptorSetLayout.clear();
	VkPipelineLayout_index.clear();
	VkDescriptorSetLayout_index.clear();
}

static void execute_compute_shader_push_descriptors()
{
	compute_shader_fixture fixture;
	fixture.data.descriptor_sets.clear();

	index_to_VkBuffer.clear();
	index_to_VkBuffer.resize(2);
	const VkBuffer input_buffer = (VkBuffer)(uintptr_t)1;
	const VkBuffer output_buffer = (VkBuffer)(uintptr_t)2;
	index_to_VkBuffer.set(0, input_buffer);
	index_to_VkBuffer.set(1, output_buffer);

	trackedcommand push { VKCMDPUSHDESCRIPTORSETKHR };
	push.data.push_descriptorset.pipelineBindPoint = VK_PIPELINE_BIND_POINT_COMPUTE;
	push.data.push_descriptorset.layout = VK_NULL_HANDLE;
	push.data.push_descriptorset.set = 0;
	push.data.push_descriptorset.descriptorWriteCount = 2;
	push.data.push_descriptorset.pDescriptorWrites = (VkWriteDescriptorSet*)calloc(2, sizeof(VkWriteDescriptorSet));
	assert(push.data.push_descriptorset.pDescriptorWrites);
	for (uint32_t i = 0; i < 2; i++)
	{
		VkWriteDescriptorSet& write = push.data.push_descriptorset.pDescriptorWrites[i];
		write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		write.dstBinding = i;
		write.descriptorCount = 1;
		write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		write.pBufferInfo = (VkDescriptorBufferInfo*)calloc(1, sizeof(VkDescriptorBufferInfo));
		assert(write.pBufferInfo);
		((VkDescriptorBufferInfo*)write.pBufferInfo)->buffer = (i == 0) ? input_buffer : output_buffer;
		((VkDescriptorBufferInfo*)write.pBufferInfo)->range = VK_WHOLE_SIZE;
	}
	fixture.cmdbuffer_data.commands.push_front(push);
	trackedcommand graphics_push { VKCMDPUSHDESCRIPTORSETKHR };
	graphics_push.data.push_descriptorset.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	graphics_push.data.push_descriptorset.layout = VK_NULL_HANDLE;
	graphics_push.data.push_descriptorset.set = 0;
	graphics_push.data.push_descriptorset.descriptorWriteCount = 2;
	graphics_push.data.push_descriptorset.pDescriptorWrites = (VkWriteDescriptorSet*)calloc(2, sizeof(VkWriteDescriptorSet));
	assert(graphics_push.data.push_descriptorset.pDescriptorWrites);
	for (uint32_t i = 0; i < 2; i++)
	{
		VkWriteDescriptorSet& write = graphics_push.data.push_descriptorset.pDescriptorWrites[i];
		write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		write.dstBinding = i;
		write.descriptorCount = 1;
		write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		write.pBufferInfo = (VkDescriptorBufferInfo*)calloc(1, sizeof(VkDescriptorBufferInfo));
		assert(write.pBufferInfo);
		((VkDescriptorBufferInfo*)write.pBufferInfo)->buffer = input_buffer;
		((VkDescriptorBufferInfo*)write.pBufferInfo)->range = VK_WHOLE_SIZE;
	}
	fixture.cmdbuffer_data.commands.insert(++fixture.cmdbuffer_data.commands.begin(), graphics_push);

	const bool executed = execute_commands(fixture.data);
	assert(executed);
	assert(fixture.output_value() == compute_shader_expected_output);
	assert(fixture.stage().calls == 1);
	assert(fixture.data.stats.commands == 4);
	assert(fixture.data.stats.execution_commands == 1);
	index_to_VkBuffer.clear();
}

static void execute_compute_shader_copy_provenance()
{
	constexpr VkDeviceSize buffer_size = sizeof(uint32_t) * 2;
	constexpr uint32_t first_value = 0x11223344;
	constexpr uint32_t second_value = 0x55667788;

	VkBuffer_index.clear();
	VkBuffer_index.resize(2);
	init_buffer(0, buffer_size);
	init_buffer(1, buffer_size);
	VkBuffer_index[0].usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	VkBuffer_index[1].usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;

	std::vector<trackedimage> images;
	std::vector<trackedtensor> tensors;
	std::vector<trackeddatagraphpipelinesession> sessions;
	suballocator allocator;
	allocator.create(VK_NULL_HANDLE, VK_NULL_HANDLE, images, VkBuffer_index, tensors, sessions, 1, false);
	allocator.add_trackedobject(0, 1, VkBuffer_index[0]);
	allocator.add_trackedobject(0, 2, VkBuffer_index[1]);

	suballoc_location input = allocator.find_buffer_memory(0);
	suballoc_location output = allocator.find_buffer_memory(1);
	std::memset(input.memory, 0, input.size);
	std::memset(output.memory, 0, output.size);
	store_u32(input, 0, first_value);
	store_u32(input, sizeof(uint32_t), second_value);
	const change_source source = make_source(21);
	VkBuffer_index[0].source.register_source(0, buffer_size, source);

	init_compute_pipeline(2, plain_copy_shader_code());

	trackedcmdbuffer cmdbuffer_data;
	cmdbuffer_data.index = 0;
	add_bind_compute_pipeline(cmdbuffer_data);
	add_dispatch(cmdbuffer_data, make_source(22));

	trackeddevice device_data;
	device_data.index = 0;
	device_data.allocator = &allocator;

	address_remapper<trackedobject> device_address_remapping;
	address_rewrite_accumulator global_output_rewrite_queue;
	std::deque<descriptor_rewrite> pending_descriptor_rewrites;
	std::vector<descriptor_buffer_payload> descriptor_buffer_payloads;

	command_execution_data data {
		.device_data = device_data,
		.cmdbuffer_data = cmdbuffer_data,
		.device_address_remapping = device_address_remapping,
		.global_output_rewrite_queue = global_output_rewrite_queue,
		.pending_descriptor_rewrites = pending_descriptor_rewrites,
		.descriptor_buffer_payloads = descriptor_buffer_payloads,
	};
	set_storage_buffer_binding(data, 0, 0, &VkBuffer_index[0], 0, buffer_size);
	set_storage_buffer_binding(data, 0, 1, &VkBuffer_index[1], 0, buffer_size);

	const bool executed = execute_commands(data);
	assert(executed);
	assert(load_u32(output, 0) == first_value);
	assert(load_u32(output, sizeof(uint32_t)) == second_value);
	assert(VkPipeline_index[0].shader_stages[0].calls == 1);
	assert(data.stats.commands == 2);
	assert(data.stats.execution_commands == 1);

	change_source copied_source;
	const bool found_source = VkBuffer_index[1].source.try_get_source(0, buffer_size, copied_source);
	assert(found_source);
	assert(same_source(copied_source, source));
	assert(global_output_rewrite_queue.empty());
	assert(descriptor_buffer_payloads.empty());

	clear_simulator_commands(cmdbuffer_data);
	allocator.destroy();
}

static void execute_compute_shader_bda_unbound_input()
{
	constexpr VkDeviceSize source_buffer_size = sizeof(uint32_t);
	constexpr VkDeviceSize output_buffer_size = sizeof(uint32_t);
	constexpr uint32_t input_value = 0x12345678;
	constexpr VkDeviceAddress capture_address = 0x440100000ull;

	VkBuffer_index.clear();
	VkBuffer_index.resize(2);
	init_buffer(0, source_buffer_size);
	init_buffer(1, output_buffer_size);
	VkBuffer_index[0].usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	VkBuffer_index[1].usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	VkBuffer_index[0].capture_device_address = capture_address;
	VkBuffer_index[0].device_address = capture_address;

	std::vector<trackedimage> images;
	std::vector<trackedtensor> tensors;
	std::vector<trackeddatagraphpipelinesession> sessions;
	suballocator allocator;
	allocator.create(VK_NULL_HANDLE, VK_NULL_HANDLE, images, VkBuffer_index, tensors, sessions, 1, false);
	allocator.add_trackedobject(0, 1, VkBuffer_index[0]);
	allocator.add_trackedobject(0, 2, VkBuffer_index[1]);

	suballoc_location source_buffer = allocator.find_buffer_memory(0);
	suballoc_location output_buffer = allocator.find_buffer_memory(1);
	std::memset(source_buffer.memory, 0, source_buffer.size);
	std::memset(output_buffer.memory, 0, output_buffer.size);
	store_u32(source_buffer, 0, input_value);
	const change_source source = make_source(31);
	VkBuffer_index[0].source.register_source(0, source_buffer_size, source);

	init_compute_pipeline(3, bda_push_read_shader_code());

	trackedcmdbuffer cmdbuffer_data;
	cmdbuffer_data.index = 0;
	const VkDeviceAddress push_values[] = { capture_address, capture_address };
	trackedcommand push_constants { VKCMDPUSHCONSTANTS };
	push_constants.source = make_source(32);
	push_constants.data.push_constants.offset = 0;
	push_constants.data.push_constants.size = sizeof(push_values);
	push_constants.data.push_constants.values = static_cast<char*>(std::malloc(sizeof(push_values)));
	assert(push_constants.data.push_constants.values);
	std::memcpy(push_constants.data.push_constants.values, push_values, sizeof(push_values));
	cmdbuffer_data.commands.push_back(push_constants);
	add_bind_compute_pipeline(cmdbuffer_data);
	add_dispatch(cmdbuffer_data, make_source(33));

	trackeddevice device_data;
	device_data.index = 0;
	device_data.allocator = &allocator;

	address_remapper<trackedobject> device_address_remapping;
	device_address_remapping.add(capture_address, &VkBuffer_index[0]);
	address_rewrite_accumulator global_output_rewrite_queue;
	std::deque<descriptor_rewrite> pending_descriptor_rewrites;
	std::vector<descriptor_buffer_payload> descriptor_buffer_payloads;

	command_execution_data data {
		.device_data = device_data,
		.cmdbuffer_data = cmdbuffer_data,
		.device_address_remapping = device_address_remapping,
		.global_output_rewrite_queue = global_output_rewrite_queue,
		.pending_descriptor_rewrites = pending_descriptor_rewrites,
		.descriptor_buffer_payloads = descriptor_buffer_payloads,
	};
	set_storage_buffer_binding(data, 0, 0, &VkBuffer_index[1], 0, output_buffer_size);

	assert(!VkBuffer_index[0].is_state(trackedobject::states::bound));
	const bool executed = execute_commands(data);
	assert(executed);
	assert(load_u32(output_buffer, 0) == input_value);
	assert(VkPipeline_index[0].shader_stages[0].calls == 1);
	assert(data.stats.commands == 3);
	assert(data.stats.execution_commands == 1);

	change_source copied_source;
	const bool found_source = VkBuffer_index[1].source.try_get_source(0, output_buffer_size, copied_source);
	assert(found_source);
	assert(same_source(copied_source, source));
	assert(global_output_rewrite_queue.size() == 1);
	const address_rewrite& rewrite = global_output_rewrite_queue.front();
	assert(same_source(rewrite.source, push_constants.source));
	assert(rewrite.markings);
	assert(rewrite.markings->count == 2);
	assert(rewrite.markings->pMarkingTypes[0] == VK_MARKING_TYPE_DEVICE_ADDRESS_ARM);
	assert(rewrite.markings->pMarkingTypes[1] == VK_MARKING_TYPE_DEVICE_ADDRESS_ARM);
	assert(rewrite.markings->pOffsets[0] == 0);
	assert(rewrite.markings->pOffsets[1] == sizeof(VkDeviceAddress));
	assert(descriptor_buffer_payloads.empty());
	for (address_rewrite& entry : global_output_rewrite_queue)
	{
		free_marked_offsets(entry.markings);
	}

	clear_simulator_commands(cmdbuffer_data);
	allocator.destroy();
}

static void execute_compute_shader_bda_composite_array()
{
	constexpr uint32_t node_count = 3;
	constexpr VkDeviceSize node_size = sizeof(VkDeviceAddress) * 2 + sizeof(uint32_t) * 2;
	constexpr VkDeviceSize nodes_size = node_size * node_count;
	constexpr VkDeviceSize target_size = sizeof(uint32_t);
	constexpr uint32_t target_count = node_count * 2;
	constexpr uint32_t output_index = 1;
	constexpr uint32_t first_target_index = 2;
	constexpr VkDeviceAddress first_target_address = 0x550100000ull;

	VkBuffer_index.clear();
	VkBuffer_index.resize(first_target_index + target_count);
	init_buffer(0, nodes_size);
	init_buffer(output_index, sizeof(uint32_t));
	VkBuffer_index[0].usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	VkBuffer_index[output_index].usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	for (uint32_t i = 0; i < target_count; i++)
	{
		const uint32_t buffer_index = first_target_index + i;
		init_buffer(buffer_index, target_size);
		VkBuffer_index[buffer_index].usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
		const VkDeviceAddress address = first_target_address + (VkDeviceAddress)i * 0x10000;
		VkBuffer_index[buffer_index].capture_device_address = address;
		VkBuffer_index[buffer_index].device_address = address;
	}

	std::vector<trackedimage> images;
	std::vector<trackedtensor> tensors;
	std::vector<trackeddatagraphpipelinesession> sessions;
	suballocator allocator;
	allocator.create(VK_NULL_HANDLE, VK_NULL_HANDLE, images, VkBuffer_index, tensors, sessions, 1, false);
	for (uint32_t i = 0; i < VkBuffer_index.size(); i++) allocator.add_trackedobject(0, i + 1, VkBuffer_index[i]);

	suballoc_location nodes = allocator.find_buffer_memory(0);
	suballoc_location output = allocator.find_buffer_memory(output_index);
	std::memset(nodes.memory, 0, nodes.size);
	std::memset(output.memory, 0, output.size);
	for (uint32_t node = 0; node < node_count; node++)
	{
		const VkDeviceSize node_offset = node * node_size;
		for (uint32_t member = 0; member < 2; member++)
		{
			const uint32_t target = node * 2 + member;
			const VkDeviceAddress address = first_target_address + (VkDeviceAddress)target * 0x10000;
			store_device_address(nodes, node_offset + member * sizeof(VkDeviceAddress), address);
			suballoc_location target_buffer = allocator.find_buffer_memory(first_target_index + target);
			std::memset(target_buffer.memory, 0, target_buffer.size);
			store_u32(target_buffer, 0, target + 1);
		}
		store_u32(nodes, node_offset + sizeof(VkDeviceAddress) * 2, 0x12340000 + node);
		store_u32(nodes, node_offset + sizeof(VkDeviceAddress) * 2 + sizeof(uint32_t), 0x56780000 + node);
	}
	const change_source nodes_source = make_source(34);
	VkBuffer_index[0].source.register_source(0, nodes_size, nodes_source);

	init_compute_pipeline(9, bda_composite_shader_code());
	trackedcmdbuffer cmdbuffer_data;
	cmdbuffer_data.index = 0;
	add_bind_compute_pipeline(cmdbuffer_data);
	add_dispatch(cmdbuffer_data, make_source(35));

	trackeddevice device_data;
	device_data.index = 0;
	device_data.allocator = &allocator;
	address_remapper<trackedobject> device_address_remapping;
	for (uint32_t i = 0; i < target_count; i++)
	{
		const VkDeviceAddress address = first_target_address + (VkDeviceAddress)i * 0x10000;
		device_address_remapping.add(address, &VkBuffer_index[first_target_index + i]);
	}
	address_rewrite_accumulator global_output_rewrite_queue;
	std::deque<descriptor_rewrite> pending_descriptor_rewrites;
	std::vector<descriptor_buffer_payload> descriptor_buffer_payloads;
	command_execution_data data {
		.device_data = device_data,
		.cmdbuffer_data = cmdbuffer_data,
		.device_address_remapping = device_address_remapping,
		.global_output_rewrite_queue = global_output_rewrite_queue,
		.pending_descriptor_rewrites = pending_descriptor_rewrites,
		.descriptor_buffer_payloads = descriptor_buffer_payloads,
	};
	set_storage_buffer_binding(data, 0, 0, &VkBuffer_index[0], 0, nodes_size);
	set_storage_buffer_binding(data, 0, 1, &VkBuffer_index[output_index], 0, sizeof(uint32_t));

	const bool executed = execute_commands(data);
	assert(executed);
	assert(load_u32(output, 0) == 3);
	assert(VkPipeline_index[0].shader_stages[0].calls == 1);
	assert(global_output_rewrite_queue.size() == 1);
	const address_rewrite& rewrite = global_output_rewrite_queue.front();
	assert(same_source(rewrite.source, nodes_source));
	assert(rewrite.markings);
	assert(rewrite.markings->count == target_count);
	for (uint32_t i = 0; i < target_count; i++)
	{
		const VkDeviceSize expected_offset = (i / 2) * node_size + (i % 2) * sizeof(VkDeviceAddress);
		assert(rewrite.markings->pMarkingTypes[i] == VK_MARKING_TYPE_DEVICE_ADDRESS_ARM);
		assert(rewrite.markings->pOffsets[i] == expected_offset);
	}
	assert(descriptor_buffer_payloads.empty());
	for (address_rewrite& entry : global_output_rewrite_queue) free_marked_offsets(entry.markings);
	clear_simulator_commands(cmdbuffer_data);
	allocator.destroy();
}

static void execute_compute_shader_bda_copied_address_chain()
{
	constexpr VkDeviceSize address_buffer_size = sizeof(VkDeviceAddress);
	constexpr VkDeviceSize output_buffer_size = sizeof(uint32_t);
	constexpr uint32_t target_value = 0xaabbccdd;
	constexpr VkDeviceAddress target_address = 0x660100000ull;

	VkBuffer_index.clear();
	VkBuffer_index.resize(4);
	init_buffer(0, address_buffer_size);
	init_buffer(1, address_buffer_size);
	init_buffer(2, output_buffer_size);
	init_buffer(3, output_buffer_size);
	VkBuffer_index[0].usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	VkBuffer_index[1].usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	VkBuffer_index[2].usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	VkBuffer_index[3].usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	VkBuffer_index[3].capture_device_address = target_address;
	VkBuffer_index[3].device_address = target_address;

	std::vector<trackedimage> images;
	std::vector<trackedtensor> tensors;
	std::vector<trackeddatagraphpipelinesession> sessions;
	suballocator allocator;
	allocator.create(VK_NULL_HANDLE, VK_NULL_HANDLE, images, VkBuffer_index, tensors, sessions, 1, false);
	allocator.add_trackedobject(0, 1, VkBuffer_index[0]);
	allocator.add_trackedobject(0, 2, VkBuffer_index[1]);
	allocator.add_trackedobject(0, 3, VkBuffer_index[2]);
	allocator.add_trackedobject(0, 4, VkBuffer_index[3]);

	suballoc_location original_address = allocator.find_buffer_memory(0);
	suballoc_location copied_address = allocator.find_buffer_memory(1);
	suballoc_location output = allocator.find_buffer_memory(2);
	suballoc_location target = allocator.find_buffer_memory(3);
	std::memset(original_address.memory, 0, original_address.size);
	std::memset(copied_address.memory, 0, copied_address.size);
	std::memset(output.memory, 0, output.size);
	std::memset(target.memory, 0, target.size);
	store_u32(target, 0, target_value);

	VkDescriptorSet_index.clear();
	VkDescriptorSet_index.resize(2);
	VkDescriptorSet_index[0].bound_buffers[descriptor_binding_slot(0, 0)] = { &VkBuffer_index[0], 0, address_buffer_size };
	VkDescriptorSet_index[0].bound_buffers[descriptor_binding_slot(1, 0)] = { &VkBuffer_index[1], 0, address_buffer_size };
	VkDescriptorSet_index[1].bound_buffers[descriptor_binding_slot(0, 0)] = { &VkBuffer_index[1], 0, address_buffer_size };
	VkDescriptorSet_index[1].bound_buffers[descriptor_binding_slot(1, 0)] = { &VkBuffer_index[2], 0, output_buffer_size };

	VkPipeline_index.clear();
	const uint32_t copy_pipeline_index = add_compute_pipeline(4, plain_copy_shader_code());
	const uint32_t bda_pipeline_index = add_compute_pipeline(5, bda_buffer_read_shader_code());

	const change_source update_source = make_source(41);
	trackedcmdbuffer cmdbuffer_data;
	cmdbuffer_data.index = 0;

	trackedcommand update_address { VKCMDUPDATEBUFFER };
	update_address.source = update_source;
	update_address.data.update_buffer.offset = 0;
	update_address.data.update_buffer.size = sizeof(VkDeviceAddress);
	update_address.data.update_buffer.buffer_index = 0;
	update_address.data.update_buffer.values = static_cast<char*>(std::malloc(sizeof(VkDeviceAddress)));
	assert(update_address.data.update_buffer.values);
	std::memcpy(update_address.data.update_buffer.values, &target_address, sizeof(target_address));
	cmdbuffer_data.commands.push_back(update_address);

	add_bind_descriptorset(cmdbuffer_data, 0);
	add_bind_compute_pipeline(cmdbuffer_data, copy_pipeline_index);
	add_dispatch(cmdbuffer_data, make_source(42));
	add_bind_descriptorset(cmdbuffer_data, 1);
	add_bind_compute_pipeline(cmdbuffer_data, bda_pipeline_index);
	add_dispatch(cmdbuffer_data, make_source(43));

	trackeddevice device_data;
	device_data.index = 0;
	device_data.allocator = &allocator;

	address_remapper<trackedobject> device_address_remapping;
	device_address_remapping.add(target_address, &VkBuffer_index[3]);
	address_rewrite_accumulator global_output_rewrite_queue;
	std::deque<descriptor_rewrite> pending_descriptor_rewrites;
	std::vector<descriptor_buffer_payload> descriptor_buffer_payloads;

	command_execution_data data {
		.device_data = device_data,
		.cmdbuffer_data = cmdbuffer_data,
		.device_address_remapping = device_address_remapping,
		.global_output_rewrite_queue = global_output_rewrite_queue,
		.pending_descriptor_rewrites = pending_descriptor_rewrites,
		.descriptor_buffer_payloads = descriptor_buffer_payloads,
	};

	const bool executed = execute_commands(data);
	assert(executed);
	VkDeviceAddress copied_value = 0;
	std::memcpy(&copied_value, copied_address.memory, sizeof(copied_value));
	assert(copied_value == target_address);
	assert(load_u32(output, 0) == target_value);
	assert(VkPipeline_index[copy_pipeline_index].shader_stages[0].calls == 1);
	assert(VkPipeline_index[bda_pipeline_index].shader_stages[0].calls == 1);
	assert(data.stats.commands == 7);
	assert(data.stats.execution_commands == 2);

	change_source copied_source;
	const bool found_source = VkBuffer_index[1].source.try_get_source(0, address_buffer_size, copied_source);
	assert(found_source);
	assert(same_source(copied_source, update_source));
	assert(global_output_rewrite_queue.size() == 1);
	const address_rewrite& rewrite = global_output_rewrite_queue.front();
	assert(same_source(rewrite.source, update_source));
	// The simulator retains the original buffer identity while copying the
	// address through the intermediate buffer.
	assert(rewrite.object_type == VK_OBJECT_TYPE_BUFFER);
	assert(rewrite.object_index == 0);
	assert(rewrite.markings);
	assert(rewrite.markings->count == 1);
	assert(rewrite.markings->pMarkingTypes[0] == VK_MARKING_TYPE_DEVICE_ADDRESS_ARM);
	assert(rewrite.markings->pOffsets[0] == 0);
	assert(descriptor_buffer_payloads.empty());
	for (address_rewrite& entry : global_output_rewrite_queue)
	{
		free_marked_offsets(entry.markings);
	}

	clear_simulator_commands(cmdbuffer_data);
	allocator.destroy();
}

static void execute_compute_shader_bda_two_lane_output_provenance()
{
	constexpr VkDeviceSize address_buffer_size = sizeof(VkDeviceAddress) * 2;
	constexpr VkDeviceSize color_buffer_size = sizeof(uint32_t) * 4;
	constexpr VkDeviceSize output_buffer_size = sizeof(uint32_t) * 4;
	constexpr VkDeviceAddress output_address = 0x770100000ull;
	constexpr uint32_t color0_lo = 0x12340000;
	constexpr uint32_t color0_hi = 0x56780000;
	constexpr uint32_t color1_lo = 0x12340001;
	constexpr uint32_t color1_hi = 0x56780001;

	VkBuffer_index.clear();
	VkBuffer_index.resize(3);
	init_buffer(0, address_buffer_size);
	init_buffer(1, color_buffer_size);
	init_buffer(2, output_buffer_size);
	VkBuffer_index[0].usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	VkBuffer_index[1].usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	VkBuffer_index[2].usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	VkBuffer_index[2].capture_device_address = output_address;
	VkBuffer_index[2].device_address = output_address;

	std::vector<trackedimage> images;
	std::vector<trackedtensor> tensors;
	std::vector<trackeddatagraphpipelinesession> sessions;
	suballocator allocator;
	allocator.create(VK_NULL_HANDLE, VK_NULL_HANDLE, images, VkBuffer_index, tensors, sessions, 1, false);
	allocator.add_trackedobject(0, 1, VkBuffer_index[0]);
	allocator.add_trackedobject(0, 2, VkBuffer_index[1]);
	allocator.add_trackedobject(0, 3, VkBuffer_index[2]);

	suballoc_location address_buffer = allocator.find_buffer_memory(0);
	suballoc_location color_buffer = allocator.find_buffer_memory(1);
	suballoc_location output_buffer = allocator.find_buffer_memory(2);
	std::memset(address_buffer.memory, 0, address_buffer.size);
	std::memset(color_buffer.memory, 0, color_buffer.size);
	std::memset(output_buffer.memory, 0, output_buffer.size);

	const VkDeviceAddress address0 = output_address;
	const VkDeviceAddress address1 = output_address + sizeof(VkDeviceAddress);
	std::memcpy(address_buffer.memory, &address0, sizeof(address0));
	std::memcpy(reinterpret_cast<char*>(address_buffer.memory) + sizeof(VkDeviceAddress), &address1, sizeof(address1));
	store_u32(color_buffer, 0, color0_lo);
	store_u32(color_buffer, sizeof(uint32_t), color0_hi);
	store_u32(color_buffer, sizeof(uint32_t) * 2, color1_lo);
	store_u32(color_buffer, sizeof(uint32_t) * 3, color1_hi);

	const change_source address_source = make_source(51);
	const change_source color_source = make_source(52);
	VkBuffer_index[0].source.register_source(0, address_buffer_size, address_source, 1, 0, VK_OBJECT_TYPE_BUFFER, 0);
	VkBuffer_index[1].source.register_source(0, color_buffer_size, color_source, 1, 0, VK_OBJECT_TYPE_BUFFER, 1);

	VkDescriptorSet_index.clear();
	VkDescriptorSet_index.resize(1);
	VkDescriptorSet_index[0].bound_buffers[descriptor_binding_slot(0, 0)] = { &VkBuffer_index[0], 0, address_buffer_size };
	VkDescriptorSet_index[0].bound_buffers[descriptor_binding_slot(1, 0)] = { &VkBuffer_index[1], 0, color_buffer_size };

	init_compute_pipeline(6, bda_two_store_shader_code());

	trackedcmdbuffer cmdbuffer_data;
	cmdbuffer_data.index = 0;
	add_bind_descriptorset(cmdbuffer_data, 0);
	add_bind_compute_pipeline(cmdbuffer_data);
	add_dispatch(cmdbuffer_data, make_source(53));

	trackeddevice device_data;
	device_data.index = 0;
	device_data.allocator = &allocator;

	address_remapper<trackedobject> device_address_remapping;
	device_address_remapping.add(output_address, &VkBuffer_index[2]);
	address_rewrite_accumulator global_output_rewrite_queue;
	std::deque<descriptor_rewrite> pending_descriptor_rewrites;
	std::vector<descriptor_buffer_payload> descriptor_buffer_payloads;

	command_execution_data data {
		.device_data = device_data,
		.cmdbuffer_data = cmdbuffer_data,
		.device_address_remapping = device_address_remapping,
		.global_output_rewrite_queue = global_output_rewrite_queue,
		.pending_descriptor_rewrites = pending_descriptor_rewrites,
		.descriptor_buffer_payloads = descriptor_buffer_payloads,
	};

	const bool executed = execute_commands(data);
	assert(executed);
	assert(load_u32(output_buffer, 0) == color0_lo);
	assert(load_u32(output_buffer, sizeof(uint32_t)) == color0_hi);
	assert(load_u32(output_buffer, sizeof(uint32_t) * 2) == color1_lo);
	assert(load_u32(output_buffer, sizeof(uint32_t) * 3) == color1_hi);
	assert(VkPipeline_index[0].shader_stages[0].calls == 1);
	assert(data.stats.commands == 3);
	assert(data.stats.execution_commands == 1);

	change_source output_source0;
	change_source output_source1;
	const bool found_output_source0 = VkBuffer_index[2].source.try_get_source(0, sizeof(VkDeviceAddress), output_source0);
	const bool found_output_source1 = VkBuffer_index[2].source.try_get_source(sizeof(VkDeviceAddress), sizeof(VkDeviceAddress), output_source1);
	assert(found_output_source0);
	assert(found_output_source1);
	assert(same_source(output_source0, color_source));
	assert(same_source(output_source1, color_source));
	assert(global_output_rewrite_queue.size() == 1);
	const address_rewrite& rewrite = global_output_rewrite_queue.front();
	assert(same_source(rewrite.source, address_source));
	assert(rewrite.object_type == VK_OBJECT_TYPE_BUFFER);
	assert(rewrite.object_index == 0);
	assert(rewrite.markings);
	assert(rewrite.markings->count == 2);
	assert(rewrite.markings->pMarkingTypes[0] == VK_MARKING_TYPE_DEVICE_ADDRESS_ARM);
	assert(rewrite.markings->pMarkingTypes[1] == VK_MARKING_TYPE_DEVICE_ADDRESS_ARM);
	assert(rewrite.markings->pOffsets[0] == 0);
	assert(rewrite.markings->pOffsets[1] == sizeof(VkDeviceAddress));
	assert(descriptor_buffer_payloads.empty());
	for (address_rewrite& entry : global_output_rewrite_queue)
	{
		free_marked_offsets(entry.markings);
	}

	clear_simulator_commands(cmdbuffer_data);
	allocator.destroy();
}

static void execute_compute_shader_bda_interleave_copied_address_provenance()
{
	constexpr VkDeviceSize address_buffer_size = sizeof(VkDeviceAddress) * 2;
	constexpr VkDeviceSize color_buffer_size = sizeof(uint32_t) * 4;
	constexpr VkDeviceSize interleave_entry_size = sizeof(uint32_t) * 4;
	constexpr VkDeviceSize interleave_color_offset = 0;
	constexpr VkDeviceSize interleave_address_offset = sizeof(uint32_t) * 2;
	constexpr VkDeviceSize interleave_buffer_size = interleave_entry_size * 2;
	constexpr VkDeviceSize output_buffer_size = sizeof(uint32_t) * 4;
	constexpr VkDeviceAddress output_address = 0x880100000ull;
	constexpr uint32_t color0_lo = 0x22340000;
	constexpr uint32_t color0_hi = 0x66780000;
	constexpr uint32_t color1_lo = 0x22340001;
	constexpr uint32_t color1_hi = 0x66780001;

	VkBuffer_index.clear();
	VkBuffer_index.resize(4);
	init_buffer(0, address_buffer_size);
	init_buffer(1, color_buffer_size);
	init_buffer(2, interleave_buffer_size);
	init_buffer(3, output_buffer_size);
	VkBuffer_index[0].usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	VkBuffer_index[1].usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	VkBuffer_index[2].usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	VkBuffer_index[3].usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	VkBuffer_index[3].capture_device_address = output_address;
	VkBuffer_index[3].device_address = output_address;

	std::vector<trackedimage> images;
	std::vector<trackedtensor> tensors;
	std::vector<trackeddatagraphpipelinesession> sessions;
	suballocator allocator;
	allocator.create(VK_NULL_HANDLE, VK_NULL_HANDLE, images, VkBuffer_index, tensors, sessions, 1, false);
	allocator.add_trackedobject(0, 1, VkBuffer_index[0]);
	allocator.add_trackedobject(0, 2, VkBuffer_index[1]);
	allocator.add_trackedobject(0, 3, VkBuffer_index[2]);
	allocator.add_trackedobject(0, 4, VkBuffer_index[3]);

	suballoc_location address_buffer = allocator.find_buffer_memory(0);
	suballoc_location color_buffer = allocator.find_buffer_memory(1);
	suballoc_location interleave_buffer = allocator.find_buffer_memory(2);
	suballoc_location output_buffer = allocator.find_buffer_memory(3);
	std::memset(address_buffer.memory, 0, address_buffer.size);
	std::memset(color_buffer.memory, 0, color_buffer.size);
	std::memset(interleave_buffer.memory, 0, interleave_buffer.size);
	std::memset(output_buffer.memory, 0, output_buffer.size);

	const VkDeviceAddress address0 = output_address;
	const VkDeviceAddress address1 = output_address + sizeof(VkDeviceAddress);
	std::memcpy(address_buffer.memory, &address0, sizeof(address0));
	std::memcpy(reinterpret_cast<char*>(address_buffer.memory) + sizeof(VkDeviceAddress), &address1, sizeof(address1));
	store_u32(color_buffer, 0, color0_lo);
	store_u32(color_buffer, sizeof(uint32_t), color0_hi);
	store_u32(color_buffer, sizeof(uint32_t) * 2, color1_lo);
	store_u32(color_buffer, sizeof(uint32_t) * 3, color1_hi);

	const change_source address_source = make_source(61);
	const change_source color_source = make_source(62);
	VkBuffer_index[0].source.register_source(0, address_buffer_size, address_source, 1, 0, VK_OBJECT_TYPE_BUFFER, 0);
	VkBuffer_index[1].source.register_source(0, color_buffer_size, color_source, 1, 0, VK_OBJECT_TYPE_BUFFER, 1);

	VkPipeline_index.clear();
	const uint32_t interleave_pipeline_index = add_compute_pipeline(7, bda_interleave_copy_shader_code());
	const uint32_t output_pipeline_index = add_compute_pipeline(8, bda_interleave_output_shader_code());

	trackeddevice device_data;
	device_data.index = 0;
	device_data.allocator = &allocator;

	address_remapper<trackedobject> device_address_remapping;
	device_address_remapping.add(output_address, &VkBuffer_index[3]);
	address_rewrite_accumulator global_output_rewrite_queue;
	std::deque<descriptor_rewrite> pending_descriptor_rewrites;
	std::vector<descriptor_buffer_payload> descriptor_buffer_payloads;

	trackedcmdbuffer interleave_cmdbuffer_data;
	interleave_cmdbuffer_data.index = 0;
	add_bind_compute_pipeline(interleave_cmdbuffer_data, interleave_pipeline_index);
	add_dispatch(interleave_cmdbuffer_data, make_source(63));

	command_execution_data interleave_data {
		.device_data = device_data,
		.cmdbuffer_data = interleave_cmdbuffer_data,
		.device_address_remapping = device_address_remapping,
		.global_output_rewrite_queue = global_output_rewrite_queue,
		.pending_descriptor_rewrites = pending_descriptor_rewrites,
		.descriptor_buffer_payloads = descriptor_buffer_payloads,
	};
	set_storage_buffer_binding(interleave_data, 0, 0, &VkBuffer_index[0], 0, address_buffer_size);
	set_storage_buffer_binding(interleave_data, 0, 1, &VkBuffer_index[1], 0, color_buffer_size);
	set_storage_buffer_binding(interleave_data, 0, 2, &VkBuffer_index[2], 0, interleave_buffer_size);

	const bool interleave_executed = execute_commands(interleave_data);
	assert(interleave_executed);
	assert(load_u32(interleave_buffer, 0) == color0_lo);
	assert(load_u32(interleave_buffer, sizeof(uint32_t)) == color0_hi);
	assert(load_u32(interleave_buffer, interleave_address_offset) == (uint32_t)address0);
	assert(load_u32(interleave_buffer, interleave_address_offset + sizeof(uint32_t)) == (uint32_t)(address0 >> 32));
	assert(load_u32(interleave_buffer, interleave_entry_size) == color1_lo);
	assert(load_u32(interleave_buffer, interleave_entry_size + sizeof(uint32_t)) == color1_hi);
	assert(load_u32(interleave_buffer, interleave_entry_size + interleave_address_offset) == (uint32_t)address1);
	assert(load_u32(interleave_buffer, interleave_entry_size + interleave_address_offset + sizeof(uint32_t)) == (uint32_t)(address1 >> 32));
	assert(VkPipeline_index[interleave_pipeline_index].shader_stages[0].calls == 1);
	assert(interleave_data.stats.commands == 2);
	assert(interleave_data.stats.execution_commands == 1);

	change_source interleave_color_source0;
	change_source interleave_color_source1;
	change_source interleave_address_source0;
	change_source interleave_address_source1;
	const bool found_interleave_color_source0 = VkBuffer_index[2].source.try_get_source(interleave_color_offset, sizeof(VkDeviceAddress), interleave_color_source0);
	const bool found_interleave_color_source1 = VkBuffer_index[2].source.try_get_source(interleave_entry_size + interleave_color_offset, sizeof(VkDeviceAddress), interleave_color_source1);
	const bool found_interleave_address_source0 = VkBuffer_index[2].source.try_get_source(interleave_address_offset, sizeof(VkDeviceAddress), interleave_address_source0);
	const bool found_interleave_address_source1 = VkBuffer_index[2].source.try_get_source(interleave_entry_size + interleave_address_offset, sizeof(VkDeviceAddress), interleave_address_source1);
	assert(found_interleave_color_source0);
	assert(found_interleave_color_source1);
	assert(found_interleave_address_source0);
	assert(found_interleave_address_source1);
	assert(same_source(interleave_color_source0, color_source));
	assert(same_source(interleave_color_source1, color_source));
	assert(same_source(interleave_address_source0, address_source));
	assert(same_source(interleave_address_source1, address_source));
	assert(global_output_rewrite_queue.empty());

	trackedcmdbuffer output_cmdbuffer_data;
	output_cmdbuffer_data.index = 0;
	add_bind_compute_pipeline(output_cmdbuffer_data, output_pipeline_index);
	add_dispatch(output_cmdbuffer_data, make_source(64));

	command_execution_data output_data {
		.device_data = device_data,
		.cmdbuffer_data = output_cmdbuffer_data,
		.device_address_remapping = device_address_remapping,
		.global_output_rewrite_queue = global_output_rewrite_queue,
		.pending_descriptor_rewrites = pending_descriptor_rewrites,
		.descriptor_buffer_payloads = descriptor_buffer_payloads,
	};
	set_storage_buffer_binding(output_data, 0, 0, &VkBuffer_index[2], 0, interleave_buffer_size);

	const bool output_executed = execute_commands(output_data);
	assert(output_executed);
	assert(load_u32(output_buffer, 0) == color0_lo);
	assert(load_u32(output_buffer, sizeof(uint32_t)) == color0_hi);
	assert(load_u32(output_buffer, sizeof(uint32_t) * 2) == color1_lo);
	assert(load_u32(output_buffer, sizeof(uint32_t) * 3) == color1_hi);
	assert(VkPipeline_index[output_pipeline_index].shader_stages[0].calls == 1);
	assert(output_data.stats.commands == 2);
	assert(output_data.stats.execution_commands == 1);

	change_source output_source0;
	change_source output_source1;
	const bool found_output_source0 = VkBuffer_index[3].source.try_get_source(0, sizeof(VkDeviceAddress), output_source0);
	const bool found_output_source1 = VkBuffer_index[3].source.try_get_source(sizeof(VkDeviceAddress), sizeof(VkDeviceAddress), output_source1);
	assert(found_output_source0);
	assert(found_output_source1);
	assert(same_source(output_source0, color_source));
	assert(same_source(output_source1, color_source));
	assert(global_output_rewrite_queue.size() == 1);
	const address_rewrite& rewrite = global_output_rewrite_queue.front();
	assert(same_source(rewrite.source, address_source));
	assert(rewrite.object_type == VK_OBJECT_TYPE_BUFFER);
	assert(rewrite.object_index == 0);
	assert(rewrite.markings);
	assert(rewrite.markings->count == 2);
	assert(rewrite.markings->pMarkingTypes[0] == VK_MARKING_TYPE_DEVICE_ADDRESS_ARM);
	assert(rewrite.markings->pMarkingTypes[1] == VK_MARKING_TYPE_DEVICE_ADDRESS_ARM);
	assert(rewrite.markings->pOffsets[0] == 0);
	assert(rewrite.markings->pOffsets[1] == sizeof(VkDeviceAddress));
	assert(descriptor_buffer_payloads.empty());
	for (address_rewrite& entry : global_output_rewrite_queue)
	{
		free_marked_offsets(entry.markings);
	}

	clear_simulator_commands(interleave_cmdbuffer_data);
	clear_simulator_commands(output_cmdbuffer_data);
	allocator.destroy();
}

static void expect_simulator_abort(void (*test)(), const char* diagnostic)
{
	FILE* output = tmpfile();
	assert(output);
	const pid_t child = fork();
	assert(child >= 0);
	if (child == 0)
	{
		const rlimit no_core = { 0, 0 };
		setrlimit(RLIMIT_CORE, &no_core);
		p__debug_destination = output;
		test();
		_exit(0);
	}
	int status = 0;
	const pid_t waited = waitpid(child, &status, 0);
	assert(waited == child);
	assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
	rewind(output);
	std::string text;
	char line[1024];
	while (fgets(line, sizeof(line), output)) text += line;
	assert(text.find(diagnostic) != std::string::npos);
	fclose(output);
}

int main(int argc, char** argv)
{
	unsigned perf_run = 0;
	int remaining = argc - 1; // zeroth is name of program

	for (int i = 1; i < argc; i++)
	{
		if (match(argv[i], "-h", "--help", remaining))
		{
			usage();
		}
		else if (match(argv[i], "-d", "--debug", remaining))
		{
			p__debug_level = get_int(argv[++i], remaining);
		}
		else if (match(argv[i], "-p", "--perf", remaining))
		{
			perf_run = get_int(argv[++i], remaining);
		}
	}

	execute_null();
	execute_copy_buffer(false);
	execute_copy_buffer(true);
	track_descriptor_set_layout_size();
	execute_compute_shader();
	execute_compressed_pointer_table(false, false);
	execute_compressed_pointer_table(false, true);
	execute_compressed_pointer_table(true, false);
	execute_compute_dispatch_dimensions(VKCMDDISPATCH);
	execute_compute_dispatch_dimensions(VKCMDDISPATCHBASE);
	execute_compute_dispatch_dimensions(VKCMDDISPATCHBASE, true);
	execute_compute_dispatch_dimensions(VKCMDDISPATCHINDIRECT);
	execute_compute_dispatch_dimensions(VKCMDDISPATCHINDIRECT2KHR);
	execute_zero_compute_dispatch();
	execute_secondary_command_buffer();
	execute_compute_shader_mutable_descriptor_buffer();
	execute_compute_shader_descriptor_buffer_array();
	execute_compute_shader_mixed_mutable_descriptor_buffer_array();
	execute_compute_shader_mutable_descriptor_buffer_array_boundary();
	execute_compute_shader_descriptor_buffer_array_fallback();
	execute_compute_shader_push_descriptors();
	execute_compute_shader_copy_provenance();
	execute_compute_shader_bda_unbound_input();
	expect_simulator_abort(execute_compute_shader_bda_composite_array, "requires unsupported full dispatch");
	expect_simulator_abort(execute_incomplete_pointer_coverage, "incomplete read-side pointer coverage");
	execute_compute_shader_bda_copied_address_chain();
	execute_compute_shader_bda_two_lane_output_provenance();
	execute_compute_shader_bda_interleave_copied_address_provenance();

	if (perf_run > 0)
	{
		compute_shader_fixture fixture;
		const auto start = std::chrono::steady_clock::now();
		for (unsigned i = 0; i < perf_run; i++)
		{
			const bool r = execute_commands(fixture.data);
			assert(r);
		}
		const auto end = std::chrono::steady_clock::now();
		assert(fixture.output_value() == compute_shader_expected_output);
		assert(fixture.stage().calls == perf_run);
		assert(fixture.data.stats.commands == (int)(perf_run * fixture.cmdbuffer_data.commands.size()));
		assert(fixture.data.stats.execution_commands == (int)perf_run);
		const uint64_t ns = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
		printf("Simulator initialization:   %10llu\n", (unsigned long long)fixture.data.stats.total_init_time);
		printf("Simulator run time:         %10llu\n", (unsigned long long)fixture.data.stats.total_spirv_run_time);
		printf("Combined simulator time:    %10llu\n", (unsigned long long)fixture.data.stats.total_spirv_run_time + fixture.data.stats.total_init_time);
		printf("Total run time:             %10llu\n", (unsigned long long)ns);
	}

	return 0;
}
