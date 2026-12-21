#include <fstream>
#include <errno.h>
#include <algorithm>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>

#include "lavatube.h"
#include "read.h"
#include "packfile.h"
#include "jsoncpp/json/reader.h"
#include "jsoncpp/json/writer.h"
#include "json_helpers.h"
#include "read_auto.h"
#include "util_auto.h"
#include "suballocator.h"
#include "markings.h"
#include "litert_lm_replay.h"

/// Mutex to enforce additional external synchronization
lava::mutex sync_mutex;

bool same_change_source(const change_source& a, const change_source& b)
{
	return a.packet == b.packet && a.frame == b.frame && a.thread == b.thread && a.call_id == b.call_id;
}

void address_rewrite_accumulator::merge(const change_source& source, const VkMarkedOffsetsARM* markings,
	VkObjectType object_type, uint32_t object_index, uint32_t stage_index)
{
	assert(markings);
	const address_rewrite_key key = {
		.packet = source.packet,
		.frame = source.frame,
		.thread = source.thread,
		.call_id = source.call_id,
		.object_type = object_type,
		.object_index = object_index,
		.stage_index = stage_index,
	};
	const auto found = index.find(key);
	if (found == index.end())
	{
		address_rewrite entry;
		entry.markings = clone_marked_offsets(markings);
		normalize_marked_offsets(entry.markings);
		entry.source = source;
		entry.object_type = object_type;
		entry.object_index = object_index;
		entry.stage_index = stage_index;
		entries.push_back(entry);
		index.emplace(key, entries.size() - 1);
		return;
	}

	address_rewrite& entry = entries.at(found->second);
	VkMarkedOffsetsARM* merged = merge_marked_offsets(entry.markings, markings);
	free_marked_offsets(entry.markings);
	entry.markings = merged;
}

std::vector<address_rewrite> address_rewrite_accumulator::take_entries()
{
	std::vector<address_rewrite> result;
	entries.swap(result);
	index.clear();
	return result;
}

void merge_rewrite_markings(address_rewrite_accumulator& queue, const change_source& source, const VkMarkedOffsetsARM* markings)
{
	merge_rewrite_markings(queue, source, markings, VK_OBJECT_TYPE_UNKNOWN, CONTAINER_NULL_VALUE, CONTAINER_NULL_VALUE);
}

void merge_rewrite_markings(address_rewrite_accumulator& queue, const change_source& source, const VkMarkedOffsetsARM* markings, VkObjectType object_type, uint32_t object_index)
{
	merge_rewrite_markings(queue, source, markings, object_type, object_index, CONTAINER_NULL_VALUE);
}

void merge_rewrite_markings(address_rewrite_accumulator& queue, const change_source& source, const VkMarkedOffsetsARM* markings, VkObjectType object_type, uint32_t object_index, uint32_t stage_index)
{
	queue.merge(source, markings, object_type, object_index, stage_index);
}

static void load_requested_extensions(const Json::Value& root, bool& has_extensions, std::vector<std::string>& extensions)
{
	extensions.clear();
	has_extensions = root.isArray();
	if (!has_extensions) return;

	extensions.reserve(root.size());
	for (const auto& ext : root)
	{
		extensions.push_back(ext.asString());
	}
}

static bool requested_extensions_contains(const std::vector<std::string>& extensions, const char* extension)
{
	return std::find(extensions.begin(), extensions.end(), extension) != extensions.end();
}

// --- file reader

lava_file_reader::lava_file_reader(lava_reader* _parent, const std::string& path, int mytid, int frames, const Json::Value& frameinfo, size_t uncompressed_size, size_t uncompressed_target, int start, int end)
	: file_reader(packed_open("thread_" + std::to_string(mytid) + ".bin", path), mytid, uncompressed_size, uncompressed_target, start == 0)
{
	parent = _parent;
	run_type = parent->run_type;
	write_output = parent->write_output;
	global_frames = frames;
	current.thread = mytid;
	current.packet = 0;
	current.frame = 0;
	current.thread = mytid;
	memset(trace_thread_name, 0, sizeof(trace_thread_name));
	if (is_isolated() && frameinfo.isMember("frames"))
	{
		print_frame_boundaries.reserve(frameinfo["frames"].size());
		for (const auto& i : frameinfo["frames"])
		{
			print_frame_boundary boundary;
			boundary.position = i["position"].asUInt64();
			boundary.next_frame = i["global_frame"].asUInt() + 1;
			print_frame_boundaries.push_back(boundary);
		}
	}

	if (frameinfo.isMember("thread_name"))
	{
		strncpy(trace_thread_name, frameinfo["thread_name"].asString().c_str(), sizeof(trace_thread_name) - 1);
		set_thread_name(trace_thread_name);
	}

	// Translate global frames to local frames and set our measurement window
	mUseFrameRange = end != -1;
	if (end != -1)
	{
		for (const auto& i : frameinfo["frames"])
		{
			if (mStart == -1 && i["global_frame"].asInt() >= start)
			{
				mStart = i["local_frame"].asInt();
			}
			if (i["global_frame"].asInt() <= end)
			{
				mEnd = i["local_frame"].asInt();
			}
			if (i["global_frame"].asInt() == i["local_frame"].asInt())
			{
				if (i["global_frame"].asInt() == end) mHaveFinalFrame = true;
				if (i["global_frame"].asInt() == start) mHaveFirstFrame = true;
			}
		}
	}
	else
	{
		local_frames = frameinfo["frames"].size();
		if (frames == frameinfo["highest_global_frame"].asInt()) mHaveFinalFrame = true;
		if (frameinfo["frames"][0]["global_frame"] == 0) mHaveFirstFrame = true;
	}
}

lava_file_reader::lava_file_reader(lava_reader* _parent, const char* packet, size_t packet_size, int mytid,
	uint32_t packet_index, uint32_t frame, uint8_t stored_stream_version)
	: file_reader(fixed_buffer_input{}, packet, packet_size, mytid, stored_stream_version)
{
	parent = _parent;
	run_type = parent->run_type;
	write_output = parent->write_output;
	global_frames = parent->global_frame_count;
	current.thread = mytid;
	current.packet = packet_index;
	current.frame = frame;
	isolated_print_frame = frame;
}

void lava_file_reader::reset_fixed_packet(const char* packet, size_t packet_size, uint32_t packet_index,
	uint32_t frame, uint8_t stored_stream_version)
{
	if (current_packet_open) ABORT("Cannot replace an incomplete fixed-buffer packet");
	reset_fixed_buffer(packet, packet_size, stored_stream_version);
	current.packet = packet_index;
	current.frame = frame;
	current.packet_type = UINT8_MAX;
	current.call_id = UINT16_MAX;
	isolated_print_frame = frame;
	printed_current_packet = false;
	terminated.store(false, std::memory_order_relaxed);
	device = VK_NULL_HANDLE;
	physicalDevice = VK_NULL_HANDLE;
	current_update_packet.clear();
	current_barrier_packet_indices.clear();
}

uint8_t lava_file_reader::step()
{
	complete_packet();
	if (parent->stop_requested())
	{
		terminated.store(true);
		return 0;
	}
	if (file_reader::done())
	{
		terminated.store(true);
		return 0; // done
	}
	release_checkpoint();
	current_packet_start = read_position;
	const uint8_t r = read_uint8_t();
	assert(r != 0); // invalid value for instrtype
	current_packet_size = read_uint32_t();
	if (current_packet_size < sizeof(uint8_t) + sizeof(uint32_t))
	{
		ABORT("Invalid packet size %u on thread %u", (unsigned)current_packet_size, (unsigned)current.thread);
	}
	current_packet_end = current_packet_start + current_packet_size;
	current.packet_type = r;
	current_packet_contains_shader_data = false;
	if (r != PACKET_VULKAN_API_CALL && r != PACKET_OPENCL_API_CALL && r != PACKET_LITERT_LM_API_CALL) current.call_id = UINT16_MAX;
	printed_current_packet = false;
	print_packet_frame = current.frame;
	if (is_isolated())
	{
		while (next_print_frame_boundary < print_frame_boundaries.size()
		       && print_frame_boundaries[next_print_frame_boundary].position <= current_packet_start)
		{
			isolated_print_frame = print_frame_boundaries[next_print_frame_boundary].next_frame;
			next_print_frame_boundary++;
		}
		print_packet_frame = isolated_print_frame;
	}
	print_packet_number = current.packet;
	current_packet_open = true;
	return r;
}

void lava_file_reader::finish_screenshot_readbacks()
{
	for (auto& capture : screenshot_readbacks)
	{
		if (!parent->screenshots().finish(capture))
		{
			DIE("Failed to write screenshot for frame %u", capture.metadata["frame"].asUInt());
		}
	}
	screenshot_readbacks.clear();
	if (stop_after_frame_boundary)
	{
		stop_after_frame_boundary = false;
		parent->request_stop(is_replay() ? device : VK_NULL_HANDLE);
	}
}

void lava_file_reader::complete_packet()
{
	if (!current_packet_open) return;
	if (read_position > current_packet_end)
	{
		ABORT("Packet %u on thread %u overread by %lu bytes", (unsigned)current.packet, (unsigned)current.thread, (unsigned long)(read_position - current_packet_end));
	}
	if (read_position < current_packet_end)
	{
		DLOG("Skipping %lu unread bytes at end of packet %u on thread %u", (unsigned long)(current_packet_end - read_position), (unsigned)current.packet, (unsigned)current.thread);
		read_position = current_packet_end;
	}
	current_packet_open = false;
	current.packet++;
	parent->thread_packet_numbers->at(current.thread).fetch_add(1, std::memory_order_relaxed);
	pool.reset();
}

void lava_file_reader::note_markings(const VkMarkedOffsetsARM* markings)
{
	if (!parent->markings_observer || !markings) return;
	parent->markings_observer(current, markings, parent->markings_observer_data);
}

lava_file_reader::~lava_file_reader()
{
	destroy_opencl_replay();
}

uint16_t lava_file_reader::read_vulkan_apicall()
{
	set_checkpoint();
	const uint16_t apicall = parent->vulkan_dictionary.at(read_uint16_t());
	(void)read_uint32_t(); // reserved for future use
	DLOG2("[t%02u f%u %06d] %s", current.thread, current.frame, (int)parent->thread_packet_numbers->at(current.thread).load(std::memory_order_relaxed) + 1, vulkan_get_function_name(apicall));
	lava_replay_func func = retrace_getcall(apicall);
	current.call_id = apicall;
	current.packet_type = PACKET_VULKAN_API_CALL;
	// replay_stop_requested may unwind out of this call before the normal per-call epilogue runs.
	func(*this);
	if (parent->print_packets && !printed_current_packet)
	{
		callback_context cb_context{ *this };
		print_params_unavailable(cb_context);
	}
	api_call_count++;
	return apicall;
}

static std::string read_optional_string(lava_file_reader& reader)
{
	const char* value = reader.read_string();
	return value ? std::string(value) : std::string();
}

static Json::Value handle_index_json(uint32_t index)
{
	if (index == CONTAINER_INVALID_INDEX || index == CONTAINER_NULL_VALUE) return Json::nullValue;
	return Json::Value(index);
}

uint16_t lava_file_reader::read_litert_lm_apicall()
{
	const uint16_t apicall = parent->litert_lm_dictionary.at(read_uint16_t());
	const uint32_t version = read_uint32_t();
	if (version != 1)
	{
		ABORT("Unsupported LiteRT-LM packet version %u; recapture with model identification enabled", version);
	}
	current.call_id = apicall;
	current.packet_type = PACKET_LITERT_LM_API_CALL;
	DLOG2("[t%02u f%u %06d] %s", current.thread, current.frame,
	      (int)parent->thread_packet_numbers->at(current.thread).load(std::memory_order_relaxed) + 1,
	      litert_lm_get_function_name(apicall));

	litert_lm_api_packet& packet = current_litert_lm_packet;
	packet.valid = true;
	switch (apicall)
	{
	case LITERT_LM_litert_lm_set_min_log_level:
		packet.log_level = read_int32_t();
		packet.result = read_int32_t();
		packet.has_result = true;
		break;
	case LITERT_LM_litert_lm_engine_settings_create:
		packet.pointer_flags = read_uint8_t();
		packet.model_path = read_optional_string(*this);
		packet.model_identity.model_id = read_optional_string(*this);
		packet.model_identity.uuid = read_optional_string(*this);
		packet.model_identity.size = read_uint64_t();
		packet.model_identity.fingerprint = read_optional_string(*this);
		packet.backend_str = read_optional_string(*this);
		packet.vision_backend_str = read_optional_string(*this);
		packet.audio_backend_str = read_optional_string(*this);
		packet.settings_index = read_uint32_t();
		packet.result = read_int32_t();
		packet.has_result = true;
		break;
	case LITERT_LM_litert_lm_engine_settings_delete:
		packet.settings_index = read_uint32_t();
		break;
	case LITERT_LM_litert_lm_engine_create:
		packet.pointer_flags = read_uint8_t();
		packet.settings_index = read_uint32_t();
		packet.engine_index = read_uint32_t();
		packet.result = read_int32_t();
		packet.has_result = true;
		break;
	case LITERT_LM_litert_lm_engine_delete:
		packet.engine_index = read_uint32_t();
		break;
	case LITERT_LM_litert_lm_session_config_create:
		packet.pointer_flags = read_uint8_t();
		packet.config_index = read_uint32_t();
		packet.result = read_int32_t();
		packet.has_result = true;
		break;
	case LITERT_LM_litert_lm_session_config_set_max_output_tokens:
		packet.config_index = read_uint32_t();
		packet.max_output_tokens = read_int32_t();
		packet.result = read_int32_t();
		packet.has_result = true;
		break;
	case LITERT_LM_litert_lm_sampler_params_create:
		packet.pointer_flags = read_uint8_t();
		packet.sampler_type = read_int32_t();
		packet.sampler_params_index = read_uint32_t();
		packet.result = read_int32_t();
		packet.has_result = true;
		break;
	case LITERT_LM_litert_lm_sampler_params_set_top_p:
		packet.sampler_params_index = read_uint32_t();
		packet.top_p = read_float();
		packet.result = read_int32_t();
		packet.has_result = true;
		break;
	case LITERT_LM_litert_lm_sampler_params_set_top_k:
		packet.sampler_params_index = read_uint32_t();
		packet.top_k = read_int32_t();
		packet.result = read_int32_t();
		packet.has_result = true;
		break;
	case LITERT_LM_litert_lm_sampler_params_set_temperature:
		packet.sampler_params_index = read_uint32_t();
		packet.temperature = read_float();
		packet.result = read_int32_t();
		packet.has_result = true;
		break;
	case LITERT_LM_litert_lm_sampler_params_set_seed:
		packet.sampler_params_index = read_uint32_t();
		packet.seed = read_int32_t();
		packet.result = read_int32_t();
		packet.has_result = true;
		break;
	case LITERT_LM_litert_lm_session_config_set_sampler_params:
		packet.config_index = read_uint32_t();
		packet.sampler_params_index = read_uint32_t();
		packet.result = read_int32_t();
		packet.has_result = true;
		break;
	case LITERT_LM_litert_lm_sampler_params_delete:
		packet.sampler_params_index = read_uint32_t();
		break;
	case LITERT_LM_litert_lm_session_config_delete:
		packet.config_index = read_uint32_t();
		break;
	case LITERT_LM_litert_lm_engine_create_session:
		packet.pointer_flags = read_uint8_t();
		packet.engine_index = read_uint32_t();
		packet.config_index = read_uint32_t();
		packet.session_index = read_uint32_t();
		packet.result = read_int32_t();
		packet.has_result = true;
		break;
	case LITERT_LM_litert_lm_session_delete:
		packet.session_index = read_uint32_t();
		break;
	case LITERT_LM_litert_lm_input_data_create:
	{
		packet.pointer_flags = read_uint8_t();
		packet.input_data_type = read_int32_t();
		packet.data_size = read_uint64_t();
		const uint32_t stored_data_size = read_uint32_t();
		packet.data.resize(stored_data_size);
		if (stored_data_size > 0) read_array(packet.data.data(), stored_data_size);
		packet.input_data_index = read_uint32_t();
		packet.result = read_int32_t();
		packet.has_result = true;
		break;
	}
	case LITERT_LM_litert_lm_input_data_delete:
		packet.input_data_index = read_uint32_t();
		break;
	case LITERT_LM_litert_lm_session_generate_content:
	{
		packet.pointer_flags = read_uint8_t();
		packet.session_index = read_uint32_t();
		packet.num_inputs = read_uint64_t();
		const uint32_t input_count = read_uint32_t();
		packet.input_indices.resize(input_count);
		for (uint32_t i = 0; i < input_count; i++)
		{
			packet.input_indices[i] = read_uint32_t();
		}
		packet.responses_index = read_uint32_t();
		packet.result = read_int32_t();
		packet.has_result = true;
		break;
	}
	case LITERT_LM_litert_lm_session_run_prefill:
	{
		packet.pointer_flags = read_uint8_t();
		packet.session_index = read_uint32_t();
		packet.num_inputs = read_uint64_t();
		const uint32_t input_count = read_uint32_t();
		packet.input_indices.resize(input_count);
		for (uint32_t i = 0; i < input_count; i++)
		{
			packet.input_indices[i] = read_uint32_t();
		}
		packet.result = read_int32_t();
		packet.has_result = true;
		break;
	}
	case LITERT_LM_litert_lm_session_run_decode:
		packet.pointer_flags = read_uint8_t();
		packet.session_index = read_uint32_t();
		packet.responses_index = read_uint32_t();
		packet.result = read_int32_t();
		packet.has_result = true;
		break;
	case LITERT_LM_litert_lm_responses_delete:
		packet.responses_index = read_uint32_t();
		break;
	case LITERT_LM_litert_lm_responses_get_num_candidates:
		packet.pointer_flags = read_uint8_t();
		packet.responses_index = read_uint32_t();
		packet.num_candidates = read_uint64_t();
		packet.result = read_int32_t();
		packet.has_result = true;
		break;
	case LITERT_LM_litert_lm_responses_get_response_text_at:
		packet.pointer_flags = read_uint8_t();
		packet.responses_index = read_uint32_t();
		packet.candidate_index = read_uint64_t();
		packet.response_text = read_optional_string(*this);
		packet.result = read_int32_t();
		packet.has_result = true;
		break;
#include "litert_lm_conversation_read.inc"
	default:
		ABORT("LiteRT-LM packet decoder does not support %s", litert_lm_get_function_name(apicall));
	}
	if (is_replay())
	{
		retrace_litert_lm_apicall(*this);
	}
	api_call_count++;
	return apicall;
}

Json::Value cli_params_base_json(const callback_context& cb)
{
	cb.params_attachment_index = 0;
	Json::Value v = from_change_source(cb.reader.current);
	return v;
}

Json::Value cli_params_attachment(const callback_context& cb)
{
	return Json::Value("[attachment " + std::to_string(cb.params_attachment_index++) + "]");
}

static Json::Value params_unavailable_json(const callback_context& cb)
{
	Json::Value v = cli_params_base_json(cb);
	v["parameters"]["TODO"] = "parameter serialization is not implemented for this hardcoded replay path";
	return v;
}

static Json::Value params_thread_barrier_json(const callback_context& cb)
{
	Json::Value params;
	const uint64_t header_size = sizeof(uint8_t) + sizeof(uint32_t);
	const uint32_t packet_size = cb.reader.packet_size();
	assert(packet_size >= header_size + sizeof(uint8_t));
	const uint64_t payload_start = cb.reader.packet_start() + header_size;
	const uint64_t payload_size = (uint64_t)packet_size - header_size;
	const char* payload = cb.reader.stream_data(payload_start);
	uint8_t thread_count = 0;
	memcpy(&thread_count, payload, sizeof(thread_count));
	params["thread_count"] = thread_count;
	const uint64_t expected_payload_size = sizeof(uint8_t) + (uint64_t)thread_count * sizeof(uint32_t);
	assert(payload_size >= expected_payload_size);
	Json::Value targets(Json::arrayValue);
	for (uint32_t i = 0; i < thread_count; i++)
	{
		const char* src = payload + sizeof(uint8_t) + i * sizeof(uint32_t);
		uint32_t packet_index = UINT32_MAX;
		memcpy(&packet_index, src, sizeof(packet_index));

		Json::Value target;
		target["thread"] = i;
		target["packet_index"] = packet_index;
		target["waited"] = i != cb.reader.current.thread;
		targets.append(target);
	}
	params["targets"] = targets;
	if (payload_size > expected_payload_size)
	{
		params["extra_payload_bytes"] = (Json::UInt64)(payload_size - expected_payload_size);
	}
	return params;
}

static Json::Value params_packet_json(const callback_context& cb)
{
	Json::Value v = cli_params_base_json(cb);
	Json::Value params;
	const output_update_packet& update = cb.reader.current_update_packet;
	const opencl_api_packet& opencl = cb.reader.current_opencl_packet;
	const litert_lm_api_packet& litert_lm = cb.reader.current_litert_lm_packet;
	if (opencl.valid)
	{
		if (cb.reader.current.call_id == OPENCL_clGetPlatformIDs)
		{
			params["num_entries"] = opencl.num_entries;
			if (opencl.platforms_present)
			{
				params["platforms"] = Json::arrayValue;
				for (uint32_t index : opencl.platform_indices) params["platforms"].append(index);
			}
			else
			{
				params["platforms"] = Json::nullValue;
			}
			if (opencl.num_platforms_present) params["num_platforms"] = opencl.num_platforms;
			else params["num_platforms"] = Json::nullValue;
		}
		else if (cb.reader.current.call_id == OPENCL_clGetDeviceIDs)
		{
			if (opencl.platform_index != CONTAINER_INVALID_INDEX)
			{
				params["platform"] = opencl.platform_index;
			}
			else
			{
				params["platform"] = Json::nullValue;
				if (opencl.platform_present) params["platform_unresolved"] = true;
			}
			params["device_type"] = (Json::UInt64)opencl.device_type;
			params["num_entries"] = opencl.num_entries;
			if (opencl.devices_present)
			{
				params["devices"] = Json::arrayValue;
				for (uint32_t index : opencl.device_indices) params["devices"].append(index);
			}
			else
			{
				params["devices"] = Json::nullValue;
			}
			if (opencl.num_devices_present) params["num_devices"] = opencl.num_devices;
			else params["num_devices"] = Json::nullValue;
		}
		else
		{
			if (opencl.context_index != CONTAINER_INVALID_INDEX) params["context"] = opencl.context_index;
			if (opencl.device_index != CONTAINER_INVALID_INDEX) params["device"] = opencl.device_index;
			if (opencl.queue_index != CONTAINER_INVALID_INDEX) params["queue"] = opencl.queue_index;
			if (opencl.buffer_index != CONTAINER_INVALID_INDEX) params["buffer"] = opencl.buffer_index;
			if (opencl.program_index != CONTAINER_INVALID_INDEX) params["program"] = opencl.program_index;
			if (opencl.kernel_index != CONTAINER_INVALID_INDEX) params["kernel"] = opencl.kernel_index;
			switch (cb.reader.current.call_id)
			{
			case OPENCL_clCreateContext:
				if (!opencl.context_device.name.empty())
				{
					params["device_name"] = opencl.context_device.name;
					params["platform_name"] = opencl.context_device.platform_name;
					params["device_type"] = (Json::UInt64)opencl.context_device.type;
					params["vendor_id"] = opencl.context_device.vendor_id;
				}
				break;
			case OPENCL_clCreateBuffer:
				params["flags"] = (Json::UInt64)opencl.flags;
				params["size"] = (Json::UInt64)opencl.size;
				break;
			case OPENCL_clEnqueueWriteBuffer:
			case OPENCL_clEnqueueReadBuffer:
				params["offset"] = (Json::UInt64)opencl.offset;
				params["size"] = (Json::UInt64)opencl.size;
				break;
			case OPENCL_clSetKernelArg:
				params["arg_index"] = opencl.arg_index;
				params["size"] = (Json::UInt64)opencl.size;
				switch (opencl.arg_kind)
				{
				case opencl_kernel_arg_kind::scalar: params["arg_kind"] = "scalar"; break;
				case opencl_kernel_arg_kind::buffer: params["arg_kind"] = "buffer"; break;
				case opencl_kernel_arg_kind::local: params["arg_kind"] = "local"; break;
				default: params["arg_kind"] = "unsupported"; break;
				}
				break;
			case OPENCL_clEnqueueNDRangeKernel:
				params["work_dim"] = opencl.work_dim;
				if (opencl.supported && opencl.result == 0)
				{
					params["global_work_size"] = Json::arrayValue;
					params["global_work_offset"] = opencl.flags & 1 ? Json::arrayValue : Json::nullValue;
					params["local_work_size"] = opencl.flags & 2 ? Json::arrayValue : Json::nullValue;
					for (uint32_t i = 0; i < opencl.work_dim; i++)
					{
						params["global_work_size"].append((Json::UInt64)opencl.global_size[i]);
						if (opencl.flags & 1) params["global_work_offset"].append((Json::UInt64)opencl.global_offset[i]);
						if (opencl.flags & 2) params["local_work_size"].append((Json::UInt64)opencl.local_size[i]);
					}
				}
				break;
			}
			params["supported"] = opencl.supported;
		}
		params["result"] = opencl.result;
	}
	else if (litert_lm.valid)
	{
		switch (cb.reader.current.call_id)
		{
		case LITERT_LM_litert_lm_set_min_log_level:
			params["level"] = litert_lm.log_level;
			break;
		case LITERT_LM_litert_lm_engine_settings_create:
			params["model_path"] = (litert_lm.pointer_flags & 1) ? Json::Value(litert_lm.model_path) : Json::nullValue;
			params["model_id"] = litert_lm.model_identity.model_id;
			params["model_uuid"] = litert_lm.model_identity.uuid;
			params["model_size"] = Json::UInt64(litert_lm.model_identity.size);
			params["model_fingerprint"] = litert_lm.model_identity.fingerprint;
			params["backend_str"] = (litert_lm.pointer_flags & 2) ? Json::Value(litert_lm.backend_str) : Json::nullValue;
			params["vision_backend_str"] = (litert_lm.pointer_flags & 4) ? Json::Value(litert_lm.vision_backend_str) : Json::nullValue;
			params["audio_backend_str"] = (litert_lm.pointer_flags & 8) ? Json::Value(litert_lm.audio_backend_str) : Json::nullValue;
			params["out_settings"] = (litert_lm.pointer_flags & 16) ? handle_index_json(litert_lm.settings_index) : Json::nullValue;
			break;
		case LITERT_LM_litert_lm_engine_settings_delete:
			params["settings"] = handle_index_json(litert_lm.settings_index);
			break;
		case LITERT_LM_litert_lm_engine_create:
			params["settings"] = handle_index_json(litert_lm.settings_index);
			params["out_engine"] = (litert_lm.pointer_flags & 2) ? handle_index_json(litert_lm.engine_index) : Json::nullValue;
			break;
		case LITERT_LM_litert_lm_engine_delete:
			params["engine"] = handle_index_json(litert_lm.engine_index);
			break;
		case LITERT_LM_litert_lm_session_config_create:
			params["out_config"] = (litert_lm.pointer_flags & 1) ? handle_index_json(litert_lm.config_index) : Json::nullValue;
			break;
		case LITERT_LM_litert_lm_session_config_set_max_output_tokens:
			params["config"] = handle_index_json(litert_lm.config_index);
			params["max_output_tokens"] = litert_lm.max_output_tokens;
			break;
		case LITERT_LM_litert_lm_sampler_params_create:
			params["type"] = litert_lm.sampler_type;
			params["out_params"] = (litert_lm.pointer_flags & 1) ? handle_index_json(litert_lm.sampler_params_index) : Json::nullValue;
			break;
		case LITERT_LM_litert_lm_sampler_params_set_top_p:
			params["params"] = handle_index_json(litert_lm.sampler_params_index);
			params["top_p"] = litert_lm.top_p;
			break;
		case LITERT_LM_litert_lm_sampler_params_set_top_k:
			params["params"] = handle_index_json(litert_lm.sampler_params_index);
			params["top_k"] = litert_lm.top_k;
			break;
		case LITERT_LM_litert_lm_sampler_params_set_temperature:
			params["params"] = handle_index_json(litert_lm.sampler_params_index);
			params["temperature"] = litert_lm.temperature;
			break;
		case LITERT_LM_litert_lm_sampler_params_set_seed:
			params["params"] = handle_index_json(litert_lm.sampler_params_index);
			params["seed"] = litert_lm.seed;
			break;
		case LITERT_LM_litert_lm_session_config_set_sampler_params:
			params["config"] = handle_index_json(litert_lm.config_index);
			params["sampler_params"] = handle_index_json(litert_lm.sampler_params_index);
			break;
		case LITERT_LM_litert_lm_sampler_params_delete:
			params["params"] = handle_index_json(litert_lm.sampler_params_index);
			break;
		case LITERT_LM_litert_lm_session_config_delete:
			params["config"] = handle_index_json(litert_lm.config_index);
			break;
		case LITERT_LM_litert_lm_engine_create_session:
			params["engine"] = handle_index_json(litert_lm.engine_index);
			params["config"] = handle_index_json(litert_lm.config_index);
			params["out_session"] = (litert_lm.pointer_flags & 4) ? handle_index_json(litert_lm.session_index) : Json::nullValue;
			break;
		case LITERT_LM_litert_lm_session_delete:
			params["session"] = handle_index_json(litert_lm.session_index);
			break;
		case LITERT_LM_litert_lm_input_data_create:
			params["type"] = litert_lm.input_data_type;
			params["size"] = (Json::UInt64)litert_lm.data_size;
			if ((litert_lm.pointer_flags & 1) && litert_lm.input_data_type == 0)
			{
				params["text"] = std::string((const char*)litert_lm.data.data(), litert_lm.data.size());
			}
			params["out_input_data"] = (litert_lm.pointer_flags & 2) ? handle_index_json(litert_lm.input_data_index) : Json::nullValue;
			break;
		case LITERT_LM_litert_lm_input_data_delete:
			params["input_data"] = handle_index_json(litert_lm.input_data_index);
			break;
		case LITERT_LM_litert_lm_session_generate_content:
			params["session"] = handle_index_json(litert_lm.session_index);
			params["num_inputs"] = (Json::UInt64)litert_lm.num_inputs;
			if (litert_lm.pointer_flags & 2)
			{
				params["inputs"] = Json::arrayValue;
				for (uint32_t index : litert_lm.input_indices) params["inputs"].append(handle_index_json(index));
			}
			else
			{
				params["inputs"] = Json::nullValue;
			}
			params["out_responses"] = (litert_lm.pointer_flags & 4) ? handle_index_json(litert_lm.responses_index) : Json::nullValue;
			break;
		case LITERT_LM_litert_lm_session_run_prefill:
			params["session"] = handle_index_json(litert_lm.session_index);
			params["num_inputs"] = (Json::UInt64)litert_lm.num_inputs;
			if (litert_lm.pointer_flags & 2)
			{
				params["inputs"] = Json::arrayValue;
				for (uint32_t index : litert_lm.input_indices) params["inputs"].append(handle_index_json(index));
			}
			else
			{
				params["inputs"] = Json::nullValue;
			}
			break;
		case LITERT_LM_litert_lm_session_run_decode:
			params["session"] = handle_index_json(litert_lm.session_index);
			params["out_responses"] = (litert_lm.pointer_flags & 2) ? handle_index_json(litert_lm.responses_index) : Json::nullValue;
			break;
		case LITERT_LM_litert_lm_responses_delete:
			params["responses"] = handle_index_json(litert_lm.responses_index);
			break;
		case LITERT_LM_litert_lm_responses_get_num_candidates:
			params["responses"] = handle_index_json(litert_lm.responses_index);
			params["out_num_candidates"] = (litert_lm.pointer_flags & 2) ? Json::Value((Json::UInt64)litert_lm.num_candidates) : Json::nullValue;
			break;
		case LITERT_LM_litert_lm_responses_get_response_text_at:
			params["responses"] = handle_index_json(litert_lm.responses_index);
			params["index"] = (Json::UInt64)litert_lm.candidate_index;
			params["out_text"] = (litert_lm.pointer_flags & 2) ? Json::Value(litert_lm.response_text) : Json::nullValue;
			break;
#include "litert_lm_conversation_print.inc"
		default:
			break;
		}
		if (litert_lm.has_result) params["result"] = litert_lm.result;
	}
	else if (update.valid)
	{
		params["packet_type"] = update.instrtype;
		params["device_index"] = update.device_index;
		params["object_index"] = update.object_index;
		params["size"] = (Json::UInt64)update.size;
		params["changed_bytes"] = (Json::UInt64)update.changed_bytes;
		if (cb.reader.parent->print_add_checksums && update.checksum_valid) params["checksum"] = update.checksum;
		params["pNext"] = json_extension(cb, update.sptr);
	}
	else if (cb.reader.current.packet_type == PACKET_THREAD_BARRIER)
	{
		params = params_thread_barrier_json(cb);
	}
	else
	{
		params["TODO"] = "packet parameter serialization not implemented";
	}
	v["parameters"] = params;
	return v;
}

void cli_params_publish(callback_context& cb, Json::Value v)
{
	lava_reader* parent = cb.reader.parent;
	parent->cli_response = v.toStyledString();
	if (parent->cli_response.empty() || parent->cli_response.back() != '\n') parent->cli_response += "\n";
	parent->cli_params_ready.store(true, std::memory_order_release);
	parent->cli_params_ready.notify_all();
}

void cli_params_unavailable(callback_context& cb)
{
	lava_reader* parent = cb.reader.parent;
	if (!parent->cli_params_requested.exchange(false, std::memory_order_acq_rel)) return;
	cli_params_publish(cb, params_unavailable_json(cb));
}

void cli_params_packet(callback_context& cb)
{
	lava_reader* parent = cb.reader.parent;
	if (!parent->cli_params_requested.exchange(false, std::memory_order_acq_rel)) return;
	cli_params_publish(cb, params_packet_json(cb));
}

static bool print_selector_matches(const lava_reader* parent, uint32_t thread, uint32_t packet)
{
	for (const print_packet_selector& selector : parent->print_selectors)
	{
		if (selector.thread == thread && selector.packet == packet) return true;
	}
	return false;
}

bool print_params_requested(callback_context& cb)
{
	lava_reader* parent = cb.reader.parent;
	const bool thread_selected = parent->print_thread_index != UINT32_MAX && cb.reader.current.thread == parent->print_thread_index;
	const bool selector_selected = print_selector_matches(parent, cb.reader.current.thread, cb.reader.print_packet_number);
	if ((!parent->print_selectors.empty() && !selector_selected)
	    || (parent->print_selectors.empty() && parent->print_thread_index != UINT32_MAX && !thread_selected)
	    || !parent->is_frame_selected(cb.reader.print_packet_frame))
	{
		cb.reader.printed_current_packet = true;
		return false;
	}
	return true;
}

static void print_mark_selectors(lava_reader* parent, uint32_t thread, uint32_t packet)
{
	for (print_packet_selector& selector : parent->print_selectors)
	{
		if (!selector.printed && selector.thread == thread && selector.packet == packet)
		{
			selector.printed = true;
			parent->print_selector_count++;
		}
	}
}

void print_params_publish(callback_context& cb, Json::Value v)
{
	lava_reader* parent = cb.reader.parent;
	const bool thread_selected = parent->print_thread_index != UINT32_MAX && cb.reader.current.thread == parent->print_thread_index;
	const bool selector_selected = print_selector_matches(parent, cb.reader.current.thread, cb.reader.print_packet_number);
	if (!parent->print_selectors.empty())
	{
		if (!selector_selected)
		{
			cb.reader.printed_current_packet = true;
			return;
		}
	}
	else if (parent->print_thread_index != UINT32_MAX && !thread_selected)
	{
		cb.reader.printed_current_packet = true;
		return;
	}
	if (!parent->is_frame_selected(cb.reader.print_packet_frame))
	{
		cb.reader.printed_current_packet = true;
		return;
	}
	v["index"] = cb.reader.print_packet_number;
	v["frame"] = cb.reader.print_packet_frame;
	Json::FastWriter writer;
	const std::string out = writer.write(v);
	lava::lock_guard lock(parent->print_mutex);
	if (parent->print_max_entries != UINT32_MAX && parent->print_entry_count >= parent->print_max_entries)
	{
		cb.reader.printed_current_packet = true;
		parent->request_stop();
		return;
	}
	if (parent->print_json_output) parent->print_json_output->push_back(v);
	else printf("%s", out.c_str());
	parent->print_entry_count++;
	if (selector_selected)
	{
		print_mark_selectors(parent, cb.reader.current.thread, cb.reader.print_packet_number);
	}
	if (parent->print_max_entries != UINT32_MAX && parent->print_entry_count >= parent->print_max_entries)
	{
		parent->request_stop();
	}
	if (!parent->print_selectors.empty() && parent->print_selector_count >= parent->print_selectors.size())
	{
		parent->request_stop();
	}
	cb.reader.printed_current_packet = true;
}

void print_params_unavailable(callback_context& cb)
{
	if (!print_params_requested(cb)) return;
	print_params_publish(cb, params_unavailable_json(cb));
}

void print_params_packet(callback_context& cb)
{
	if (!print_params_requested(cb)) return;
	print_params_publish(cb, params_packet_json(cb));
}

// --- trace reader

lava_reader::~lava_reader()
{
	if (litert_lm_replay)
	{
		delete litert_lm_replay;
		litert_lm_replay = nullptr;
	}
	delete thread_packet_numbers;
	for (auto& t : thread_streams)
	{
		delete t;
	}
	thread_streams.clear();
}

void lava_reader::finalize()
{
	const double total_time_ms = ((gettime() - mStartTime.load()) / 1000000UL);
	const double fps = (total_time_ms > 0.0) ? ((double)global_frame_count / (total_time_ms / 1000.0)) : 0.0;
	if (is_replay()) ILOG("==== %.2f ms, %u frames (%.2f fps) ====", total_time_ms, global_frame_count, fps);
	Json::Value out;
	out["fps"] = fps;
	out["frames"] = global_frame_count;
	out["time"] = total_time_ms;
	uint64_t runner = 0;
	uint64_t worker = 0;
	for (unsigned i = 0; i < threads.size(); i++)
	{
		uint64_t runner_local = 0;
		uint64_t worker_local = 0;
		thread_streams[i]->stop_measurement(worker_local, runner_local);
		DLOG("CPU time thread %u - readahead worker %lu, API runner %lu", i, (long unsigned)worker_local, (long unsigned)runner_local);
		runner += runner_local;
		worker += worker_local;
	}
	struct timespec stop_process_cpu_usage;
	if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &stop_process_cpu_usage) != 0)
	{
		ELOG("Failed to get process CPU usage at stop time: %s", strerror(errno));
	}
	uint64_t process_time = 0;
	if (timespec_less(&stop_process_cpu_usage, &process_cpu_usage))
	{
		ELOG("Failed to measure process CPU usage: stop time precedes start time");
	}
	else
	{
		process_time = diff_timespec(&stop_process_cpu_usage, &process_cpu_usage);
	}
	if (is_replay()) ILOG("CPU time spent in ms - readahead workers %lu, API runners %lu, full process %lu", (long unsigned)worker, (long unsigned)runner, (long unsigned)process_time);
	out["readahead_workers_time"] = worker;
	out["api_runners_time"] = runner;
	out["process_time"] = process_time;
	if (is_replay() && litert_lm_replay)
	{
		const Json::Value sessions = litert_lm_replay->report_statistics();
		if (!sessions.empty()) out["litert_lm"]["sessions"] = sessions;
		const Json::Value conversations = litert_lm_replay->report_statistics(true);
		if (!conversations.empty()) out["litert_lm"]["conversations"] = conversations;
		out["litert_lm"]["outputs"] = litert_lm_replay->outputs;
		if (!litert_lm_replay->embeddings.empty()) out["litert_lm"]["embeddings"] = litert_lm_replay->embeddings;
	}
	if (is_replay() && litert_verify_output)
	{
		litert_lm_replay_state empty;
		Json::Value verification = (litert_lm_replay ? litert_lm_replay : &empty)->report_verification();
		if (verification["status"].asString() != "passed") exit_status.store(1, std::memory_order_relaxed);
		out["litert_lm"]["verification"] = verification;
	}
	if (out_fptr)
	{
		write_json(out_fptr, out);
		fclose(out_fptr);
		out_fptr = nullptr;
	}
}

bool lava_reader::cleanup_after_stop()
{
	if (!stop_requested() || !is_replay() || thread_streams.empty()) return false;
	const VkDevice cleanup_device = reinterpret_cast<VkDevice>(mCleanupDevice.load(std::memory_order_acquire));
	if (cleanup_device == VK_NULL_HANDLE) return false;
	wrap_vkDeviceWaitIdle(cleanup_device);
	terminate_all(*thread_streams.front(), cleanup_device);
	return true;
}

/// Test-only: return the result code LAVATUBE_TEST_RETVAL_RESULT wants the current API call to
/// report, once per replay. The environment value has the form "<function_name>,<nonzero code>".
static VkResult replay_test_forced_retval(lava_file_reader& reader)
{
	lava_reader* parent = reader.parent;
	if (parent->test_retval_result_call.empty()
	    || parent->test_retval_result_call != vulkan_get_function_name(reader.current.call_id))
	{
		return VK_SUCCESS;
	}
	const int_fast32_t forced = parent->test_retval_result_code.exchange(0, std::memory_order_acq_rel);
	if (forced == 0) return VK_SUCCESS;
	WLOG("LAVATUBE TEST: simulating unexpected API result %s in %s", errorString((VkResult)forced), parent->test_retval_result_call.c_str());
	return (VkResult)forced;
}

static bool compatible_replay_status(uint16_t call_id, VkResult stored_retval, VkResult retval)
{
	if ((stored_retval != VK_SUCCESS && stored_retval != VK_SUBOPTIMAL_KHR)
	    || (retval != VK_SUBOPTIMAL_KHR && retval != VK_ERROR_OUT_OF_DATE_KHR)) return false;
	return call_id == VKACQUIRENEXTIMAGEKHR || call_id == VKACQUIRENEXTIMAGE2KHR || call_id == VKQUEUEPRESENTKHR;
}

void check_retval(lava_file_reader& reader, VkResult stored_retval, VkResult& retval)
{
	if (reader.is_replay() && retval == VK_ERROR_DEVICE_LOST) stop_replay_device_lost(reader, reader.device);
	const VkResult forced_retval = replay_test_forced_retval(reader); // TBD replace later with chameleon / layer injection
	if (forced_retval != VK_SUCCESS) retval = forced_retval;
	if (retval == stored_retval) return;
	// A replay success is usable even when capture returned a status or error. Other status
	// differences require an explicit per-command compatibility rule.
	if (retval == VK_SUCCESS || compatible_replay_status(reader.current.call_id, stored_retval, retval)) return;

	const char* result = errorString(retval);
	const char* call_name = vulkan_get_function_name(reader.current.call_id);
	lava_reader* parent = reader.parent;
	parent->cli_error_count.fetch_add(1, std::memory_order_relaxed);
	if (!parent->cli_service.load(std::memory_order_acquire))
	{
		ABORT("LAVATUBE ERROR: Returncode does not match stored value in %s, got result: %s (code %d, stored %d)", call_name, result, (int)retval, (int)stored_retval);
	}
	if (retval == VK_ERROR_DEVICE_LOST)
	{
		// Fatal: the device cannot be relied on for further replay. Stop all replay threads but
		// keep the service reachable so the final state can still be inspected (abort mode).
		FELOG("LAVATUBE ERROR: fatal replay error in %s: %s (code %d), entering abort mode", call_name, result, (int)retval);
		parent->request_abort(reader, retval);
		reader.throw_stop_requested();
	}
	WLOG("LAVATUBE ERROR: Returncode does not match stored value in %s, got result: %s (code %d, stored %d), pausing replay", call_name, result, (int)retval, (int)stored_retval);
	reader.cli_error_packet.store(reader.current.packet, std::memory_order_relaxed);
	reader.cli_error_mark.store(retval, std::memory_order_release);
}

bool lava_reader::abort_requested() const
{
	lava::lock_guard guard(mAbortMutex);
	return mAbortRequested;
}

std::string lava_reader::abort_reason() const
{
	lava::lock_guard guard(mAbortMutex);
	return mAbortReason;
}

void lava_reader::request_abort(lava_file_reader& reader, VkResult retval)
{
	{
		lava::lock_guard guard(mAbortMutex);
		if (!mAbortRequested)
		{
			mAbortRequested = true;
			mAbortReason = std::string(errorString(retval)) + " in "
			             + vulkan_get_function_name(reader.current.call_id)
			             + " (thread " + std::to_string(reader.current.thread)
			             + ", packet " + std::to_string(reader.current.packet) + ")";
		}
	}
	exit_status.store(1, std::memory_order_relaxed);
	request_stop();
}

lava_file_reader& lava_reader::file_reader(uint16_t thread_id)
{
	return *thread_streams.at(thread_id);
}

void lava_reader::self_test() const
{
	assert(thread_streams.size() == threads.size());
	assert(thread_packet_numbers);
	retrace_self_test();
	for (const trackeddevice& device_data : VkDevice_index)
	{
		if (device_data.allocator) (void)device_data.allocator->self_test();
	}
	for (const lava_file_reader* reader : thread_streams)
	{
		assert(reader);
		reader->self_test();
	}
}

#if defined(__linux__) && !defined(__ANDROID__) && defined(STATX_BTIME)
static std::string trace_file_timestamp(int64_t seconds, uint32_t nanoseconds)
{
	const time_t timestamp = (time_t)seconds;
	struct tm utc = {};
	if (!gmtime_r(&timestamp, &utc)) return {};

	char date[32] = {};
	if (strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%S", &utc) == 0) return {};

	char value[48] = {};
	snprintf(value, sizeof(value), "%s.%09uZ", date, nanoseconds);
	return value;
}
#endif

void lava_reader::collect_trace_file_info(const std::string& path)
{
	if (mPackedFile == path) return;

	struct stat64 status = {};
	if (stat64(path.c_str(), &status) == -1) ABORT("Failed to stat trace file %s: %s", path.c_str(), strerror(errno));
	if (status.st_size < 0) ABORT("Trace file %s has an invalid size", path.c_str());

	mPackedFile = path;
	mTraceFileSize = (uint64_t)status.st_size;
	mTraceFileDevice = (uint64_t)status.st_dev;
	mTraceFileInode = (uint64_t)status.st_ino;
	mTraceFileCreationTimestamp.clear();

#if defined(__linux__) && !defined(__ANDROID__) && defined(STATX_BTIME)
	struct statx extended_status = {};
	if (statx(AT_FDCWD, path.c_str(), AT_STATX_SYNC_AS_STAT, STATX_BTIME, &extended_status) == 0
		&& (extended_status.stx_mask & STATX_BTIME) != 0)
	{
		mTraceFileCreationTimestamp = trace_file_timestamp(extended_status.stx_btime.tv_sec, extended_status.stx_btime.tv_nsec);
	}
#endif
}

void lava_reader::init_metadata(const std::string& path)
{
	// read dictionary
	collect_trace_file_info(path);
	Json::Value dict = packed_json("dictionary.json", mPackedFile);
	for (const std::string& funcname : dict.getMemberNames())
	{
		const uint16_t trace_index = dict[funcname].asInt(); // old index
		const uint16_t opencl_index = opencl_get_function_id(funcname.c_str());
		if (opencl_index != UINT16_MAX)
		{
			opencl_dictionary[trace_index] = opencl_index;
			continue;
		}
		const uint16_t litert_lm_index = litert_lm_get_function_id(funcname.c_str());
		if (litert_lm_index != UINT16_MAX)
		{
			litert_lm_dictionary[trace_index] = litert_lm_index;
			continue;
		}
		const uint16_t retrace_index = retrace_getid(funcname.c_str()); // new index
		if (retrace_index != UINT16_MAX) vulkan_dictionary[trace_index] = retrace_index; // map old index to new
		else DLOG("Function %s from trace dictionary not supported! If used, we will fail!", funcname.c_str());
	}

	// read limits and allocate the global remapping structures
	retrace_init(*this, packed_json("limits.json", mPackedFile));
	Json::Value trackable = packed_json("tracking.json", mPackedFile);
	trackable_read(trackable);

	// Set initial value, in case no start frame reached
	if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &process_cpu_usage) != 0)
	{
		ELOG("Failed to initialize process CPU usage: %s", strerror(errno));
	}

	Json::Value meta = packed_json("metadata.json", mPackedFile);
	const int num_threads = meta["threads"].asInt();
	global_frame_count = meta["global_frames"].asInt();
	stored_version_major = meta["lavatube_version_major"].asInt();
	stored_version_minor = meta["lavatube_version_minor"].asInt();
	stored_version_patch = meta["lavatube_version_patch"].asInt();
	load_requested_extensions(meta["instanceRequested"]["enabledExtensions"], has_stored_instance_requested_extensions, stored_instance_requested_extensions);
	load_requested_extensions(meta["deviceRequested"]["enabledExtensions"], has_stored_device_requested_extensions, stored_device_requested_extensions);
	trace_uses_trace_helpers = has_stored_device_requested_extensions
		&& requested_extensions_contains(stored_device_requested_extensions, VK_ARM_TRACE_HELPERS_EXTENSION_NAME);

	// initialize threads -- note that this happens before threading begins, so thread safe
	threads.resize(num_threads);
	thread_packet_numbers = new std::vector<std::atomic_uint_fast32_t>(num_threads);
}

void lava_reader::init(const std::string& path)
{
	init_metadata(path);

	// Test-only hook to exercise unexpected API result handling in service mode
	const char* test_result = getenv("LAVATUBE_TEST_RETVAL_RESULT");
	if (test_result)
	{
		const char* comma = strchr(test_result, ',');
		if (comma && comma != test_result && comma[1] != '\0')
		{
			test_retval_result_call.assign(test_result, comma - test_result);
			char* end = nullptr;
			errno = 0;
			const long parsed = strtol(comma + 1, &end, 10);
			if (errno == 0 && end != comma + 1 && *end == '\0' && parsed != 0
			    && parsed >= INT_FAST32_MIN && parsed <= INT_FAST32_MAX)
			{
				test_retval_result_code.store((int_fast32_t)parsed, std::memory_order_relaxed);
			}
		}
		if (test_retval_result_code.load(std::memory_order_relaxed) == 0)
		{
			WLOG("Ignoring invalid LAVATUBE_TEST_RETVAL_RESULT value: %s", test_result);
		}
	}

	const int num_threads = threads.size();
	thread_streams.resize(num_threads);

	for (int thread_id = 0; thread_id < num_threads; thread_id++)
	{
		Json::Value frameinfo = packed_json("frames_" + _to_string(thread_id) + ".json", path);
		const uint64_t uncompressed_size = frameinfo["uncompressed_size"].asUInt64();
		if (uncompressed_size > SIZE_MAX) ABORT("Trace thread %d exceeds the supported stream size", thread_id);
		size_t uncompressed_target = uncompressed_size;
		if (frameinfo.isMember("frames") && mEnd > 0)
		{
			for (const auto& v : frameinfo["frames"])
			{
				if (v["global_frame"] == mEnd + 1) { uncompressed_target = v["position"].asUInt(); break; }
			}
		}
		thread_streams[thread_id] = new lava_file_reader(this, mPackedFile, thread_id, global_frame_count, frameinfo, uncompressed_size, uncompressed_target, mStart, mEnd);
	}

	if (create_results_file)
	{
		out_fptr = fopen("lavaresults.json", "w");
		if (!out_fptr) ABORT("Failed to open results file: %s", strerror(errno));
	}
	mStartTime.store(gettime());
}

void lava_reader::dump_info()
{
	// App info
	Json::Value meta = packed_json("metadata.json", mPackedFile);
	printf("App name: %s\n", meta["applicationInfo"]["applicationName"].asCString());
	printf("App version: %s\n", meta["applicationInfo"]["applicationVersion"].asCString());
	printf("App engine: %s\n", meta["applicationInfo"]["engineName"].asCString());
	printf("Traced device name: %s\n", meta["devicePresented"]["deviceName"].asCString());
	printf("Traced device version: %s\n", meta["devicePresented"]["apiVersion"].asCString());
	printf("Frames: %d\n", meta["global_frames"].asInt());
	// Trace info
	Json::Value tracking = packed_json("tracking.json", mPackedFile);
	printf("Swapchains:\n");
	for (const auto& item : tracking["VkSwapchainKHR"])
	{
		printf("\t%d: %dx%d\n", item["index"].asInt(), item["width"].asInt(), item["height"].asInt());
	}
	// Limits
	Json::Value limits = packed_json("limits.json", mPackedFile);
	printf("Resources:\n");
	for (const std::string& key : limits.getMemberNames())
	{
		if (limits[key].asInt() > 0)
		{
			printf("\t%s : %d\n", key.c_str(), limits[key].asInt());
		}
	}
	// Read each thread
	if (p__debug_level > 0)
	{
		std::vector<std::string> files = packed_files(mPackedFile, "frames_");
		for (unsigned thread = 0; thread < files.size(); thread++)
		{
			Json::Value t = packed_json("frames_" + _to_string(thread) + ".json", mPackedFile);
			printf("Thread %u:\n", thread);
			printf("\tFrames: %d\n", (int)t["frames"].size());
			printf("\tUncompressed size: %u\n", t["uncompressed_size"].asUInt());
		}
	}
}
