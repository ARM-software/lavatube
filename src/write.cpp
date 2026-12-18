#include <algorithm>
#include <cctype>
#include <fstream>
#include <cstring>
#include <errno.h>
#include <unistd.h>

#ifdef VK_USE_PLATFORM_ANDROID_KHR
#include <sys/system_properties.h>
#endif

#include "write.h"
#include "write_auto.h"
#include "packfile.h"
#include "density/src/density_api.h"

// Important: Keep this first.
lava::mutex frame_mutex;

// Keep track of which thread we are currently running in, and how many there are
static thread_local int tid = -1;

// --- helpers

static inline void sntimef(char *str, size_t bufSize, const char *format)
{
	time_t utcTime = time(nullptr);
	tm *tmv = localtime(&utcTime);
	strftime(str, bufSize, format, tmv);
}

static void append_sorted_strings(Json::Value& array, const std::unordered_set<std::string>& values)
{
	std::vector<std::string> sorted(values.begin(), values.end());
	std::sort(sorted.begin(), sorted.end());
	for (const std::string& value : sorted) array.append(value);
}

static std::string trim_extension_name(const std::string& value)
{
	size_t first = 0;
	while (first < value.size() && std::isspace(static_cast<unsigned char>(value[first]))) first++;
	size_t last = value.size();
	while (last > first && std::isspace(static_cast<unsigned char>(value[last - 1]))) last--;
	return value.substr(first, last - first);
}

static bool valid_extension_name(const std::string& name)
{
	if (name.size() < 6 || name.compare(0, 3, "VK_") != 0) return false;
	const size_t vendor_end = name.find('_', 3);
	if (vendor_end == std::string::npos || vendor_end == 3 || vendor_end + 1 == name.size()) return false;
	for (size_t i = 3; i < vendor_end; i++)
	{
		const unsigned char c = static_cast<unsigned char>(name[i]);
		if (!std::isupper(c) && !std::isdigit(c)) return false;
	}
	for (size_t i = vendor_end + 1; i < name.size(); i++)
	{
		const unsigned char c = static_cast<unsigned char>(name[i]);
		if (!std::isalnum(c) && c != '_') return false;
	}
	return true;
}

static void parse_blacklisted_extensions(trace_metadata& meta) REQUIRES(frame_mutex)
{
	const char* value = getenv("LAVATUBE_BLACKLIST_EXTENSIONS");
	if (!value) return;

	const std::string list(value);
	size_t start = 0;
	while (start <= list.size())
	{
		const size_t comma = list.find(',', start);
		const std::string name = trim_extension_name(list.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
		if (!valid_extension_name(name)) DIE("Invalid Vulkan extension name in LAVATUBE_BLACKLIST_EXTENSIONS: '%s'", name.c_str());
		meta.blacklisted_extensions.insert(name);
		if (comma == std::string::npos) break;
		start = comma + 1;
	}
}

static void write_removed_strings(Json::Value& parent, const char* key, const std::unordered_set<std::string>& values)
{
	parent[key] = Json::arrayValue;
	append_sorted_strings(parent[key], values);
}

static void rewrite_enabled_extensions(Json::Value& target, const Json::Value& original, const std::unordered_set<std::string>& enabled)
{
	target = Json::arrayValue;

	std::unordered_set<std::string> seen;
	if (original.isArray())
	{
		for (const Json::Value& value : original)
		{
			const std::string name = value.asString();
			if (enabled.count(name) == 0 || seen.count(name)) continue;
			target.append(name);
			seen.insert(name);
		}
	}

	std::unordered_set<std::string> remainder = enabled;
	for (const std::string& name : seen) remainder.erase(name);
	append_sorted_strings(target, remainder);
}

static void preserve_trace_helper_extensions(Json::Value& target, const Json::Value& original)
{
	if (!original.isArray()) return;
	for (const Json::Value& value : original)
	{
		const std::string name = value.asString();
		if (name != VK_ARM_TRACE_HELPERS_EXTENSION_NAME && name != VK_ARM_EXPLICIT_HOST_UPDATES_EXTENSION_NAME) continue;
		bool found = false;
		for (const Json::Value& current : target)
		{
			if (current.asString() == name) found = true;
		}
		if (!found) target.append(name);
	}
}

static void log_removed_strings(const char* heading, const std::unordered_set<std::string>& values)
{
	if (values.empty()) return;
	ILOG("%s", heading);
	std::vector<std::string> sorted(values.begin(), values.end());
	std::sort(sorted.begin(), sorted.end());
	for (const std::string& value : sorted) ILOG("\t%s", value.c_str());
}

static void merge_tracking_field(Json::Value& dst, const Json::Value& src, const char* field)
{
	if (!dst.isObject() || !src.isObject()) return;
	for (const std::string& type_name : dst.getMemberNames())
	{
		if (!src.isMember(type_name)) continue;
		Json::Value& dst_array = dst[type_name];
		const Json::Value& src_array = src[type_name];
		if (!dst_array.isArray() || !src_array.isArray()) continue;
		for (Json::ArrayIndex i = 0; i < dst_array.size(); i++)
		{
			Json::Value& dst_value = dst_array[i];
			if (!dst_value.isObject() || !dst_value.isMember("index")) continue;
			const Json::ArrayIndex index = dst_value["index"].asUInt();
			if (index >= src_array.size()) continue;
			const Json::Value& src_value = src_array[index];
			if (!src_value.isObject() || !src_value.isMember("index") || src_value["index"].asUInt() != index) continue;
			if (!src_value.isMember(field)) continue;
			dst_value[field] = src_value[field];
		}
	}
}

static bool has_suffix(const std::string& value, const char* suffix)
{
	const size_t suffix_len = strlen(suffix);
	return value.size() >= suffix_len && value.compare(value.size() - suffix_len, suffix_len, suffix) == 0;
}

static const char* trace_pack_suffix()
{
	return ".api";
}

static std::string trace_pack_path(const std::string& path, bool explicit_output)
{
	if (has_suffix(path, ".api")) return path;
	if (explicit_output) return path + trace_pack_suffix();
	return path + trace_pack_suffix();
}

// --- trace file writer

lava_file_writer::lava_file_writer(uint16_t _tid, lava_writer* _parent, bool _thread_barriers_active) : file_writer(_tid), parent(_parent)
{
	current.thread = _tid;
	current.packet = 0;
	run = parent->run;
	write_output = parent->write_output;
	thread_barriers_active.store(_thread_barriers_active, std::memory_order_relaxed);
	get_thread_name(thread_name);
	if (p__disable_multithread_compress) disable_multithreaded_compress();
	if (p__disable_multithread_writeout) disable_multithreaded_writeout();
}

void lava_file_writer::set(const std::string& path)
{
	assert(mPath.empty());
	std::string fname = path + "/thread_" + _to_string((unsigned)current.thread) + ".bin";
	mPath = path;
	file_writer::set(fname);
}

void lava_file_writer::push_thread_barriers()
{
	if (write_output && !parent->output_thread_barriers) return;
	frame_mutex.lock();
	int size = parent->thread_streams.size();
	for (int i = 0; i < size; i++)
	{
		if (i == thread_index()) continue;
		if (!parent->thread_streams.at(i)->thread_barriers_active.load(std::memory_order_acquire)) continue;
		DLOG2("Pushing thread barrier to thread %d", i);
		parent->thread_streams.at(i)->pending_barrier = true;
	}
	frame_mutex.unlock();
}

void lava_file_writer::inject_thread_barrier()
{
	int size = parent->thread_streams.size();
	std::vector<uint32_t> packet_indices(size);
	for (int i = 0; i < size; i++)
	{
		packet_indices[i] = parent->thread_streams.at(i)->current.packet;
	}
	write_thread_barrier(packet_indices);
	DLOG2("Injected thread barrier on thread %d with %d targets", thread_index(), size);
}

void lava_file_writer::write_thread_barrier(const std::vector<uint32_t>& packet_indices)
{
	assert(packet_indices.size() <= UINT8_MAX);
	begin_packet(PACKET_THREAD_BARRIER);
	write_uint8_t(packet_indices.size());
	for (uint32_t packet_index : packet_indices)
	{
		assert(packet_index != UINT32_MAX);
		write_uint32_t(packet_index);
	}
	end_packet();
}

lava_file_writer::~lava_file_writer()
{
	end_packet();
	self_test();
	file_writer::finalize();

	// Write out per-frame data
	Json::Value v;
	int highest = 0;
	if (thread_name[0] != '\0') v["thread_name"] = thread_name;
	v["frames"] = Json::arrayValue;
	v["uncompressed_size"] = (Json::Value::Int64)uncompressed_bytes;
	for (const framedata& frame : frames)
	{
		Json::Value k;
		k["global_frame"] = frame.global_frame;
		k["local_frame"] = frame.local_frame;
		k["position"] = (Json::Value::Int64)frame.start_pos;
		k["packet"] = frame.packet_index;
		v["frames"].append(k);
		highest = std::max(highest, frame.global_frame);
	}
	v["uncompressed_sizes"] = Json::arrayValue;
	v["compressed_sizes"] = Json::arrayValue;
	for (const auto i : uncompressed_sizes) v["uncompressed_sizes"].append((Json::Value::UInt64)i);
	for (const auto i : compressed_sizes) v["compressed_sizes"].append((Json::Value::UInt64)i);
	v["packet_checkpoints"] = Json::arrayValue;
	for (const packet_checkpoint& checkpoint : packet_checkpoints)
	{
		Json::Value k;
		k["packet"] = checkpoint.packet;
		k["position"] = (Json::Value::UInt64)checkpoint.position;
		v["packet_checkpoints"].append(k);
	}
	DLOG("Wrapping up thread %u with %d frames", current.thread, highest);
	v["highest_global_frame"] = highest;
	const std::string path = mPath + "/frames_" + _to_string((unsigned)current.thread) + ".json";
	write_json(path, v);
}

void lava_file_writer::new_frame(int global_frame)
{
	framedata data;
	data.start_pos = uncompressed_bytes;
	data.packet_index = current.packet;
	data.global_frame = global_frame;
	data.local_frame = current.frame;
	frames.push_back(data);
	assert(global_frame >= (int)current.frame);
	current.frame++;
	self_test();
}

void lava_file_writer::begin_packet(uint8_t type)
{
	end_packet();
	const uint64_t chunk_offset = current_chunk_uncompressed_offset();
	if (packet_checkpoints.empty() || chunk_offset > checkpoint_chunk_offset)
	{
		packet_checkpoint checkpoint;
		checkpoint.packet = current.packet;
		checkpoint.position = uncompressed_bytes;
		packet_checkpoints.push_back(checkpoint);
		checkpoint_chunk_offset = chunk_offset;
	}
	current.packet_type = type;
	if (type != PACKET_VULKAN_API_CALL) current.call_id = UINT16_MAX;
	packet_start = uncompressed_bytes;
	write_uint8_t(type);
	packet_size = write_later_uint32_t(0);
	packet_open = true;
}

void lava_file_writer::end_packet()
{
	if (!packet_open) return;
	assert(packet_size);
	const uint64_t size = uncompressed_bytes - packet_start;
	if (size > UINT32_MAX)
	{
		ABORT("Packet on thread %u is too large: %lu bytes", (unsigned)current.thread, (unsigned long)size);
	}
	*packet_size = (uint32_t)size;
	packet_size = nullptr;
	packet_open = false;
	thaw();
	current.packet++;
}

// --- trace writer

static lava_writer _instance;

lava_writer& lava_writer::instance()
{
	return _instance;
}

#ifdef VK_USE_PLATFORM_ANDROID_KHR
void lava_writer::start_android_finish_monitor()
{
	if (android_finish_monitor_running.load(std::memory_order_acquire))
	{
		return;
	}
	if (android_finish_monitor_thread.joinable())
	{
		if (android_finish_monitor_thread.get_id() == std::this_thread::get_id())
		{
			android_finish_monitor_thread.detach();
		}
		else
		{
			android_finish_monitor_thread.join();
		}
	}
	android_finish_monitor_running.store(true, std::memory_order_release);

	android_finish_monitor_thread = std::thread([this]()
	{
		while (android_finish_monitor_running.load(std::memory_order_acquire))
		{
			char value[PROP_VALUE_MAX] = {};
			if (__system_property_get("debug.vulkan.lavatube.finish", value) > 0 && strcmp(value, "1") == 0)
			{
				bool do_finish = false;
				{
					lava::lock_guard lock(frame_mutex);
					do_finish = should_serialize;
				}
				if (do_finish)
				{
					ILOG("Android finish property set, serializing trace");
					serialize();
					finish();
				}
				android_finish_monitor_running.store(false, std::memory_order_release);
				return;
			}
			usleep(200000);
		}
	});
}
#endif

void lava_writer::set(const std::string& path)
{
	ensure_started(path);
}

void lava_writer::ensure_started(const std::string& path)
{
	{
		lava::lock_guard lock(frame_mutex);
		if (should_serialize) return;

		mPath = path + "_tmp";
		mPack = trace_pack_path(path, false);
		write_output = false;
		ILOG("Base path is set to %s", mPath.c_str());

		const int result = mkdir(mPath.c_str(), 0755);
		if (result != 0)
		{
			ELOG("Failed to create \"%s\": %s", mPath.c_str(), strerror(errno));
		}

		for (unsigned i = 0; i < thread_streams.size(); i++)
		{
			thread_streams.at(i)->write_output = false;
			thread_streams.at(i)->set(mPath);
		}
		should_serialize = true;
	}
#ifdef VK_USE_PLATFORM_ANDROID_KHR
	start_android_finish_monitor();
#endif
}

void lava_writer::set_output(const std::string& packed_path)
{
	mPack = trace_pack_path(packed_path, true);
	mPath = mPack + "_tmp";
	write_output = true;
	ILOG("Output path is set to %s", mPack.c_str());

	if (access(mPath.c_str(), F_OK) == 0)
	{
		erase_directory(mPath);
	}

	int result = mkdir(mPath.c_str(), 0755);
	if (result != 0)
	{
		ELOG("Failed to create \"%s\": %s", mPath.c_str(), strerror(errno));
	}

	frame_mutex.lock();
	for (unsigned i = 0; i < thread_streams.size(); i++)
	{
		thread_streams.at(i)->write_output = true;
		thread_streams.at(i)->set(mPath);
	}
	frame_mutex.unlock();

	should_serialize = true;
#ifdef VK_USE_PLATFORM_ANDROID_KHR
	start_android_finish_monitor();
#endif
}

lava_writer::lava_writer() : global_frame(0)
{
	frame_mutex.lock();
	parse_blacklisted_extensions(meta);

	(void)vulkan_feature_detection_get();

	// assign a fake UUID, so that we get SPIR-V instead of cached pipeline data.
	// the start is "rdoc", and the end is the time that this call was first made
	// 0123456789ABCDEF
	// rdocyymmddHHMMSS
	// we pass size+1 so that there's room for a null terminator (the UUID doesn't
	// need a null terminator as it's a fixed size non-string array)
	sntimef(fakeUUID, VK_UUID_SIZE + 1, "rdoc%y%m%d%H%M%S");

	library = vkuCreateWrapper();
	mJson["lavatube_version_major"] = LAVATUBE_VERSION_MAJOR;
	mJson["lavatube_version_minor"] = LAVATUBE_VERSION_MINOR;
	mJson["lavatube_version_patch"] = LAVATUBE_VERSION_PATCH;
	mJson["vulkan_header_version"] = version_to_string(VK_HEADER_VERSION);
	mJson["blacklistedExtensions"] = Json::arrayValue;
	append_sorted_strings(mJson["blacklistedExtensions"], meta.blacklisted_extensions);

	frame_mutex.unlock();
}

lava_writer::~lava_writer()
{
#ifdef VK_USE_PLATFORM_ANDROID_KHR
	android_finish_monitor_running.store(false, std::memory_order_release);
	if (android_finish_monitor_thread.joinable())
	{
		if (android_finish_monitor_thread.get_id() == std::this_thread::get_id())
		{
			android_finish_monitor_thread.detach();
		}
		else
		{
			android_finish_monitor_thread.join();
		}
	}
#endif
	if (should_serialize)
	{
		ELOG("Destructor called, but not yet finished! Trying to wrap things up...");
		serialize();
	}
	else DLOG("Writer wrapping up cleanly...");
	finish();
	vkuDestroyWrapper(library);
}

void lava_writer::serialize()
{
	lava::lock_guard lock(frame_mutex);
	assert(!mPath.empty());
	const bool has_opencl_calls = opencl_layer.platform_id_calls.load(std::memory_order_relaxed) != 0
		|| opencl_layer.device_id_calls.load(std::memory_order_relaxed) != 0
		|| opencl_layer.object_calls.load(std::memory_order_relaxed) != 0;
	const bool has_litert_lm_calls = litert_lm_layer.api_calls.load(std::memory_order_relaxed) != 0;

	// write dictionary to JSON file
	std::string dict_path = mPath + "/dictionary.json";
	Json::Value jd;
	for (const auto& pair : records.function_table)
	{
		jd[pair.first] = (unsigned)pair.second;
	}
	if (has_opencl_calls)
	{
		for (const auto& pair : opencl_function_table())
		{
			jd[pair.first] = (unsigned)(OPENCL_DICTIONARY_BASE + pair.second);
		}
	}
	if (has_litert_lm_calls)
	{
		for (const auto& pair : litert_lm_function_table())
		{
			jd[pair.first] = (unsigned)(LITERT_LM_DICTIONARY_BASE + pair.second);
		}
	}
	write_json(dict_path, jd);

	// over-write these in case something was not used
	feature_detection* f = vulkan_feature_detection_get();
	std::unordered_set<std::string> removed_features10;
	std::unordered_set<std::string> removed_features11;
	std::unordered_set<std::string> removed_features12;
	std::unordered_set<std::string> removed_features13;
	std::unordered_set<std::string> removed_features14;
	if (meta.app.stored_VkPhysicalDeviceFeatures2) removed_features10 = f->adjust_VkPhysicalDeviceFeatures(meta.app.stored_VkPhysicalDeviceFeatures2->features);
	if (meta.app.stored_VkPhysicalDeviceVulkan11Features) removed_features11 = f->adjust_VkPhysicalDeviceVulkan11Features(*meta.app.stored_VkPhysicalDeviceVulkan11Features);
	if (meta.app.stored_VkPhysicalDeviceVulkan12Features) removed_features12 = f->adjust_VkPhysicalDeviceVulkan12Features(*meta.app.stored_VkPhysicalDeviceVulkan12Features);
	if (meta.app.stored_VkPhysicalDeviceVulkan13Features) removed_features13 = f->adjust_VkPhysicalDeviceVulkan13Features(*meta.app.stored_VkPhysicalDeviceVulkan13Features);
	if (meta.app.stored_VkPhysicalDeviceVulkan14Features) removed_features14 = f->adjust_VkPhysicalDeviceVulkan14Features(*meta.app.stored_VkPhysicalDeviceVulkan14Features);
	auto removed_device_exts = f->adjust_device_extensions(meta.app.device_extensions);
	auto removed_instance_exts = f->adjust_instance_extensions(meta.app.instance_extensions);
	Json::Value& r = mJson;
	Json::Value instance_requested_extensions = r["instanceRequested"]["enabledExtensions"];
	Json::Value device_requested_extensions = r["deviceRequested"]["enabledExtensions"];
	rewrite_enabled_extensions(r["instanceRequested"]["enabledExtensions"], instance_requested_extensions, meta.app.instance_extensions);
	rewrite_enabled_extensions(r["deviceRequested"]["enabledExtensions"], device_requested_extensions, meta.app.device_extensions);
	if (write_output)
	{
		preserve_trace_helper_extensions(r["deviceRequested"]["enabledExtensions"],
			mInputMetadata["deviceRequested"]["enabledExtensions"]);
	}
	write_removed_strings(r["instanceRequested"], "removedExtensions", removed_instance_exts);
	write_removed_strings(r["deviceRequested"], "removedExtensions", removed_device_exts);
	r["deviceRequested"]["removedFeatures"] = Json::objectValue;
	if (meta.app.stored_VkPhysicalDeviceFeatures2)
	{
		r["deviceRequested"]["VkPhysicalDeviceFeatures"] = writeVkPhysicalDeviceFeatures2(*meta.app.stored_VkPhysicalDeviceFeatures2);
		write_removed_strings(r["deviceRequested"]["removedFeatures"], "VkPhysicalDeviceFeatures", removed_features10);
	}
	if (meta.app.stored_VkPhysicalDeviceVulkan11Features)
	{
		r["deviceRequested"]["VkPhysicalDeviceVulkan11Features"] = writeVkPhysicalDeviceVulkan11Features(*meta.app.stored_VkPhysicalDeviceVulkan11Features);
		write_removed_strings(r["deviceRequested"]["removedFeatures"], "VkPhysicalDeviceVulkan11Features", removed_features11);
	}
	if (meta.app.stored_VkPhysicalDeviceVulkan12Features)
	{
		r["deviceRequested"]["VkPhysicalDeviceVulkan12Features"] = writeVkPhysicalDeviceVulkan12Features(*meta.app.stored_VkPhysicalDeviceVulkan12Features);
		write_removed_strings(r["deviceRequested"]["removedFeatures"], "VkPhysicalDeviceVulkan12Features", removed_features12);
	}
	if (meta.app.stored_VkPhysicalDeviceVulkan13Features)
	{
		r["deviceRequested"]["VkPhysicalDeviceVulkan13Features"] = writeVkPhysicalDeviceVulkan13Features(*meta.app.stored_VkPhysicalDeviceVulkan13Features);
		write_removed_strings(r["deviceRequested"]["removedFeatures"], "VkPhysicalDeviceVulkan13Features", removed_features13);
	}
	if (meta.app.stored_VkPhysicalDeviceVulkan14Features)
	{
		r["deviceRequested"]["VkPhysicalDeviceVulkan14Features"] = writeVkPhysicalDeviceVulkan14Features(*meta.app.stored_VkPhysicalDeviceVulkan14Features);
		write_removed_strings(r["deviceRequested"]["removedFeatures"], "VkPhysicalDeviceVulkan14Features", removed_features14);
	}
	log_removed_strings("Feature detection removed unused instance extensions:", removed_instance_exts);
	log_removed_strings("Feature detection removed unused device extensions:", removed_device_exts);
	log_removed_strings("Feature detection removed unused device features from VkPhysicalDeviceFeatures:", removed_features10);
	log_removed_strings("Feature detection removed unused device features from VkPhysicalDeviceVulkan11Features:", removed_features11);
	log_removed_strings("Feature detection removed unused device features from VkPhysicalDeviceVulkan12Features:", removed_features12);
	log_removed_strings("Feature detection removed unused device features from VkPhysicalDeviceVulkan13Features:", removed_features13);
	log_removed_strings("Feature detection removed unused device features from VkPhysicalDeviceVulkan14Features:", removed_features14);

	// write metadata to JSON file
	mJson["vulkan_header_version"] = version_to_string(VK_HEADER_VERSION);
	mJson["global_frames"] = global_frame + 1; // +1 since zero-indexed
	mJson["threads"] = (unsigned)thread_streams.size();
	write_json(mPath + "/metadata.json", mJson);

	// write limits
	Json::Value limits = trace_limits(this);
	if (has_opencl_calls)
	{
		limits["cl_platform_id"] = opencl_layer.platform_index.size();
		limits["cl_device_id"] = opencl_layer.device_index.size();
	}
	if (has_litert_lm_calls)
	{
		limits["LiteRtLmEngineSettings"] = litert_lm_layer.settings_index.size();
		limits["LiteRtLmEngine"] = litert_lm_layer.engine_index.size();
		limits["LiteRtLmSessionConfig"] = litert_lm_layer.session_config_index.size();
		limits["LiteRtLmSamplerParams"] = litert_lm_layer.sampler_params_index.size();
		limits["LiteRtLmSession"] = litert_lm_layer.session_index.size();
		limits["LiteRtLmInputData"] = litert_lm_layer.input_data_index.size();
		limits["LiteRtLmResponses"] = litert_lm_layer.responses_index.size();
		limits["LiteRtLmConversationConfig"] = litert_lm_layer.conversation_config_index.size();
		limits["LiteRtLmConversationOptionalArgs"] = litert_lm_layer.conversation_optional_args_index.size();
		limits["LiteRtLmConversation"] = litert_lm_layer.conversation_index.size();
		limits["LiteRtLmJsonResponse"] = litert_lm_layer.json_response_index.size();
		limits["LiteRtLmEmbeddingEngineSettings"] = litert_lm_layer.embedding_settings_index.size();
		limits["LiteRtLmEmbeddingEngine"] = litert_lm_layer.embedding_engine_index.size();
		limits["LiteRtLmEmbeddingOptions"] = litert_lm_layer.embedding_options_index.size();
		limits["LiteRtLmEmbeddingResponse"] = litert_lm_layer.embedding_response_index.size();

	}
	write_json(mPath + "/limits.json", limits);

	// write out tracking info for each object
	Json::Value tracking = trackable_json(this);
	if (opencl_layer.platform_index.size())
	{
		tracking["cl_platform_id"] = Json::arrayValue;
		for (const trackable* data : opencl_layer.platform_index.iterate())
		{
			Json::Value value = trackable_json(data);
			value["index"] = data->index;
			tracking["cl_platform_id"].append(value);
		}
	}
	if (opencl_layer.device_index.size())
	{
		tracking["cl_device_id"] = Json::arrayValue;
		for (const trackedcldevice* data : opencl_layer.device_index.iterate())
		{
			Json::Value value = trackable_json(data);
			value["index"] = data->index;
			value["parent_platform_index"] = data->parent_platform_index;
			tracking["cl_device_id"].append(value);
		}
	}
	if (litert_lm_layer.settings_index.size())
	{
		tracking["LiteRtLmEngineSettings"] = Json::arrayValue;
		for (const trackedlitertlmsettings* data : litert_lm_layer.settings_index.iterate())
		{
			Json::Value value = trackable_json(data);
			value["index"] = data->index;
			if (!data->model_name.empty()) value["model_name"] = data->model_name;
			value["model_id"] = data->model_identity.model_id;
			value["model_uuid"] = data->model_identity.uuid;
			value["model_size"] = Json::UInt64(data->model_identity.size);
			value["model_fingerprint"] = data->model_identity.fingerprint;
			if (!data->backend.empty()) value["backend"] = data->backend;
			tracking["LiteRtLmEngineSettings"].append(value);
		}
	}
	if (litert_lm_layer.engine_index.size())
	{
		tracking["LiteRtLmEngine"] = Json::arrayValue;
		for (const trackedlitertlmengine* data : litert_lm_layer.engine_index.iterate())
		{
			Json::Value value = trackable_json(data);
			value["index"] = data->index;
			value["settings_index"] = data->settings_index;
			tracking["LiteRtLmEngine"].append(value);
		}
	}
	if (litert_lm_layer.session_config_index.size())
	{
		tracking["LiteRtLmSessionConfig"] = Json::arrayValue;
		for (const trackable* data : litert_lm_layer.session_config_index.iterate())
		{
			Json::Value value = trackable_json(data);
			value["index"] = data->index;
			tracking["LiteRtLmSessionConfig"].append(value);
		}
	}
	if (litert_lm_layer.sampler_params_index.size())
	{
		tracking["LiteRtLmSamplerParams"] = Json::arrayValue;
		for (const trackable* data : litert_lm_layer.sampler_params_index.iterate())
		{
			Json::Value value = trackable_json(data);
			value["index"] = data->index;
			tracking["LiteRtLmSamplerParams"].append(value);
		}
	}
	if (litert_lm_layer.session_index.size())
	{
		tracking["LiteRtLmSession"] = Json::arrayValue;
		for (const trackedlitertlmsession* data : litert_lm_layer.session_index.iterate())
		{
			Json::Value value = trackable_json(data);
			value["index"] = data->index;
			value["engine_index"] = data->engine_index;
			value["config_index"] = data->config_index;
			tracking["LiteRtLmSession"].append(value);
		}
	}
	if (litert_lm_layer.input_data_index.size())
	{
		tracking["LiteRtLmInputData"] = Json::arrayValue;
		for (const trackable* data : litert_lm_layer.input_data_index.iterate())
		{
			Json::Value value = trackable_json(data);
			value["index"] = data->index;
			tracking["LiteRtLmInputData"].append(value);
		}
	}
	if (litert_lm_layer.responses_index.size())
	{
		tracking["LiteRtLmResponses"] = Json::arrayValue;
		for (const trackable* data : litert_lm_layer.responses_index.iterate())
		{
			Json::Value value = trackable_json(data);
			value["index"] = data->index;
			tracking["LiteRtLmResponses"].append(value);
		}
	}
	if (litert_lm_layer.conversation_config_index.size())
	{
		tracking["LiteRtLmConversationConfig"] = Json::arrayValue;
		for (const trackable* data : litert_lm_layer.conversation_config_index.iterate())
		{
			Json::Value value = trackable_json(data);
			value["index"] = data->index;
			tracking["LiteRtLmConversationConfig"].append(value);
		}
	}

	if (litert_lm_layer.conversation_optional_args_index.size())
	{
		tracking["LiteRtLmConversationOptionalArgs"] = Json::arrayValue;
		for (const trackable* data : litert_lm_layer.conversation_optional_args_index.iterate())
		{
			Json::Value value = trackable_json(data);
			value["index"] = data->index;
			tracking["LiteRtLmConversationOptionalArgs"].append(value);
		}
	}

	if (litert_lm_layer.conversation_index.size())
	{
		tracking["LiteRtLmConversation"] = Json::arrayValue;
		for (const trackable* data : litert_lm_layer.conversation_index.iterate())
		{
			Json::Value value = trackable_json(data);
			value["index"] = data->index;
			tracking["LiteRtLmConversation"].append(value);
		}
	}

	if (litert_lm_layer.json_response_index.size())
	{
		tracking["LiteRtLmJsonResponse"] = Json::arrayValue;
		for (const trackable* data : litert_lm_layer.json_response_index.iterate())
		{
			Json::Value value = trackable_json(data);
			value["index"] = data->index;
			tracking["LiteRtLmJsonResponse"].append(value);
		}
	}

	if (litert_lm_layer.embedding_settings_index.size())
	{
		tracking["LiteRtLmEmbeddingEngineSettings"] = Json::arrayValue;
		for (const trackedlitertlmsettings* data : litert_lm_layer.embedding_settings_index.iterate())
		{
			Json::Value value = trackable_json(data);
			value["index"] = data->index;
			if (!data->model_name.empty()) value["model_name"] = data->model_name;
			value["model_id"] = data->model_identity.model_id;
			value["model_uuid"] = data->model_identity.uuid;
			value["model_size"] = Json::UInt64(data->model_identity.size);
			value["model_fingerprint"] = data->model_identity.fingerprint;
			if (!data->backend.empty()) value["backend"] = data->backend;
			tracking["LiteRtLmEmbeddingEngineSettings"].append(value);
		}
	}
	if (litert_lm_layer.embedding_engine_index.size())
	{
		tracking["LiteRtLmEmbeddingEngine"] = Json::arrayValue;
		for (const trackable* data : litert_lm_layer.embedding_engine_index.iterate())
		{
			Json::Value value = trackable_json(data);
			value["index"] = data->index;
			tracking["LiteRtLmEmbeddingEngine"].append(value);
		}
	}

	if (litert_lm_layer.embedding_options_index.size())
	{
		tracking["LiteRtLmEmbeddingOptions"] = Json::arrayValue;
		for (const trackable* data : litert_lm_layer.embedding_options_index.iterate())
		{
			Json::Value value = trackable_json(data);
			value["index"] = data->index;
			tracking["LiteRtLmEmbeddingOptions"].append(value);
		}
	}

	if (litert_lm_layer.embedding_response_index.size())
	{
		tracking["LiteRtLmEmbeddingResponse"] = Json::arrayValue;
		for (const trackable* data : litert_lm_layer.embedding_response_index.iterate())
		{
			Json::Value value = trackable_json(data);
			value["index"] = data->index;
			tracking["LiteRtLmEmbeddingResponse"].append(value);
		}
	}

	if (write_output)
	{
		merge_tracking_field(tracking, mInputTracking, "updates");
		merge_tracking_field(tracking, mInputTracking, "written");
	}
	write_json(mPath + "/tracking.json", tracking);

}

bool lava_writer::claim_finalization()
{
	lava::lock_guard lock(frame_mutex);
	if (!should_serialize || finalization_claimed
	    || active_vulkan_instances.load(std::memory_order_acquire) != 0
	    || opencl_layer.initialized.load(std::memory_order_acquire)
	    || litert_lm_layer.active_engines.load(std::memory_order_acquire) != 0
	    || litert_lm_layer.active_settings.load(std::memory_order_acquire) != 0)
	{
		return false;
	}
	finalization_claimed = true;
	return true;
}

void lava_writer::release_finalization()
{
	lava::lock_guard lock(frame_mutex);
	assert(finalization_claimed);
	finalization_claimed = false;
}

void lava_writer::finish()
{
	lava::lock_guard lock(frame_mutex);
#ifdef VK_USE_PLATFORM_ANDROID_KHR
	android_finish_monitor_running.store(false, std::memory_order_release);
#endif

	if ((p__external_memory || p__debug_level >= 1) && mem_allocated > 0)
	{
		ILOG("Memory allocated %lu, wasted %lu", (unsigned long)mem_allocated, (unsigned long)mem_wasted);
	}
	mem_allocated = 0;
	mem_wasted = 0;
	meta.device.reset();
	meta.app.reset();
	should_serialize = false;
	for (unsigned i = 0; i < thread_streams.size(); i++)
	{
		delete thread_streams.at(i);
	}
	thread_streams.clear();
	if (!mPath.empty())
	{
		if (p__delete_empty_trace && records.VkDevice_index.size() == 0
		    && opencl_layer.platform_id_calls.load(std::memory_order_relaxed) == 0
		    && opencl_layer.device_id_calls.load(std::memory_order_relaxed) == 0
		    && opencl_layer.object_calls.load(std::memory_order_relaxed) == 0
		    && litert_lm_layer.api_calls.load(std::memory_order_relaxed) == 0)
		{
			ILOG("No device was created; deleting empty trace %s", mPack.c_str());
			erase_directory(mPath);
		}
		else if (!pack_directory(mPack, mPath, true))
		{
			ELOG("Failed to pack result files!");
		}
	}
	mPath = "";
	mJson = Json::Value();
	mInputTracking = Json::Value();
	opencl_layer.platform_index.clear();
	opencl_layer.device_index.clear();
	opencl_layer.context_index.clear();
	opencl_layer.queue_index.clear();
	opencl_layer.buffer_index.clear();
	opencl_layer.program_index.clear();
	opencl_layer.kernel_index.clear();
	opencl_layer.object_calls.store(0, std::memory_order_relaxed);
	opencl_layer.platform_id_calls.store(0, std::memory_order_relaxed);
	opencl_layer.device_id_calls.store(0, std::memory_order_relaxed);
	opencl_layer.known_platform_count.store(UINT32_MAX, std::memory_order_relaxed);
	litert_lm_layer.settings_index.clear();
	litert_lm_layer.engine_index.clear();
	litert_lm_layer.session_config_index.clear();
	litert_lm_layer.sampler_params_index.clear();
	litert_lm_layer.session_index.clear();
	litert_lm_layer.input_data_index.clear();
	litert_lm_layer.responses_index.clear();
	litert_lm_layer.conversation_config_index.clear();
	litert_lm_layer.conversation_optional_args_index.clear();
	litert_lm_layer.conversation_index.clear();
	litert_lm_layer.json_response_index.clear();
	litert_lm_layer.embedding_settings_index.clear();
	litert_lm_layer.embedding_engine_index.clear();
	litert_lm_layer.embedding_options_index.clear();
	litert_lm_layer.embedding_response_index.clear();

	litert_lm_layer.bypassed_instances.clear();
	litert_lm_layer.bypassed_devices.clear();
	litert_lm_layer.api_calls.store(0, std::memory_order_relaxed);
	litert_lm_layer.active_engines.store(0, std::memory_order_relaxed);
	litert_lm_layer.active_settings.store(0, std::memory_order_relaxed);
	litert_lm_layer.active_call_depth.store(0, std::memory_order_relaxed);
	global_frame.exchange(0);
	tid = -1;
	preserve_output_handle_indices = true;
	vulkan_feature_detection_reset();
}

void lava_writer::make_writer(unsigned index, bool thread_barriers_active)
{
	lava::lock_guard lock(frame_mutex);
	if (index == UINT32_MAX)
	{
		index = thread_streams.size();
	}
	assert(index == thread_streams.size());
	tid = index;
	lava_file_writer* f = new lava_file_writer(index, this, thread_barriers_active);
	if (!mPath.empty())
	{
		f->set(mPath);
	}
	if (!write_output) f->inject_thread_barrier();
	thread_streams.emplace_back(std::move(f));
	DLOG("Created thread %d, currently %d threads", (int)index, (int)thread_streams.size());
}

void lava_writer::bind_thread(unsigned index)
{
	assert(index < thread_streams.size());
	tid = index;
	thread_streams.at(index)->capture_thread_name();
}

void lava_writer::prepare_threads(unsigned count)
{
	while (thread_streams.size() < count)
	{
		make_writer(thread_streams.size(), false);
	}
}

lava_file_writer& lava_writer::file_writer()
{
	if (tid == -1) // this thread does not yet have its own lava_file_writer, so create one
	{
		make_writer();
	}
	return *thread_streams.at(tid);
}

void lava_writer::new_frame()
{
	frame_mutex.lock();

	// inform all workers
	for (unsigned i = 0; i < thread_streams.size(); i++)
	{
		thread_streams.at(i)->new_frame(global_frame);
	}

	global_frame++;
	frame_mutex.unlock();
}
