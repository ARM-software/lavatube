// Vulkan trace common code

#pragma once

#include "litert_lm_model.h"
#include <assert.h>
#include <atomic>
#include <thread>
#include <cstdint>
#include <list>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <cstring>
#include <stdio.h>
#include <functional>

#include <CL/cl_layer.h>

#include "external/tracetooltests/src/usagetracker/vulkan_feature_detect.h"
#include "containers.h"
#include "lavamutex.h"
#include "file_format.h"
#include "filewriter.h"
#include "lavatube.h"
#include "write_resource_auto.h"
#include "jsoncpp/json/value.h"

/// A global to make static thread analysis easier. This MUST be the first variable constructed, or
/// we will have trouble on destruction. Also never assume this variable is safe during program
/// termination _except_ inside write.cpp
extern EXPORT lava::mutex frame_mutex;

struct framedata
{
	/// start position in the uncompressed byte stream for this frame
	uint64_t start_pos;
	uint32_t packet_index;
	int global_frame;
	int local_frame;
};

union result_value
{
	VkResult result;
	VkDeviceAddress device_address;
	VkDeviceSize device_size;
	uint32_t uint_32;
	uint64_t uint_64;
	PFN_vkVoidFunction function;
};

struct surface_create_packet
{
	VkInstance instance = VK_NULL_HANDLE;
	uint32_t stored_sType = 0;
	VkBaseOutStructure* pNext = nullptr;
	uint32_t flags = 0;
	int32_t x = 0;
	int32_t y = 0;
	int32_t width = 0;
	int32_t height = 0;
	int32_t border = 0;
	int32_t depth = 0;
	VkResult retval = VK_SUCCESS;
	uint32_t surface_index = CONTAINER_NULL_VALUE;
};

struct trace_capabilities
{
	void reset()
	{
		delete stored_device_properties; stored_device_properties = nullptr;
		delete stored_VkPhysicalDeviceFeatures2; stored_VkPhysicalDeviceFeatures2 = nullptr;
		delete stored_VkPhysicalDeviceVulkan11Features; stored_VkPhysicalDeviceVulkan11Features = nullptr;
		delete stored_VkPhysicalDeviceVulkan12Features; stored_VkPhysicalDeviceVulkan12Features = nullptr;
		delete stored_VkPhysicalDeviceVulkan13Features; stored_VkPhysicalDeviceVulkan13Features = nullptr;
		delete stored_VkPhysicalDeviceVulkan14Features; stored_VkPhysicalDeviceVulkan14Features = nullptr;
		delete stored_driver_properties; stored_driver_properties = nullptr;
		stored_api_version = 0;
		instance_extensions.clear();
		device_extensions.clear();
	}

	~trace_capabilities() { reset(); }

	VkPhysicalDeviceProperties* stored_device_properties = nullptr;
	VkPhysicalDeviceFeatures2* stored_VkPhysicalDeviceFeatures2 = nullptr;
	VkPhysicalDeviceVulkan11Features* stored_VkPhysicalDeviceVulkan11Features = nullptr;
	VkPhysicalDeviceVulkan12Features* stored_VkPhysicalDeviceVulkan12Features = nullptr;
	VkPhysicalDeviceVulkan13Features* stored_VkPhysicalDeviceVulkan13Features = nullptr;
	VkPhysicalDeviceVulkan14Features* stored_VkPhysicalDeviceVulkan14Features = nullptr;
	VkPhysicalDeviceDriverProperties* stored_driver_properties = nullptr;
	uint32_t stored_api_version = 0;

	std::unordered_set<std::string> instance_extensions;
	std::unordered_set<std::string> device_extensions;
};

struct trace_metadata
{
	/// Capture policy: extension names hidden from the application.
	std::unordered_set<std::string> blacklisted_extensions GUARDED_BY(frame_mutex);

	/// What the device told the app it is capable of, modified by us
	trace_capabilities device GUARDED_BY(frame_mutex);
	VkPhysicalDeviceExternalMemoryHostPropertiesEXT external_memory = {};

	/// What the app asked for, modified by us
	trace_capabilities app GUARDED_BY(frame_mutex);
};

class lava_writer;

EXPORT void trace_finalize_if_inactive();

struct trackedcldevice : trackable
{
	uint32_t parent_platform_index = CONTAINER_INVALID_INDEX;
};

struct opencl_layer_runtime_state
{
	cl_icd_dispatch target_dispatch = {};
	cl_icd_dispatch layer_dispatch = {};
	trace_remap<cl_platform_id, trackable> platform_index;
	trace_remap<cl_device_id, trackedcldevice> device_index;
	trace_remap<cl_context, trackable> context_index;
	trace_remap<cl_command_queue, trackable> queue_index;
	trace_remap<cl_mem, trackable> buffer_index;
	trace_remap<cl_program, trackable> program_index;
	trace_remap<cl_kernel, trackable> kernel_index;
	std::atomic_uint_fast64_t object_calls { 0 };
	std::atomic_uint_fast64_t platform_id_calls { 0 };
	std::atomic_uint_fast64_t device_id_calls { 0 };
	std::atomic_uint_fast32_t known_platform_count { UINT32_MAX };
	std::atomic_bool initialized { false };
};

struct trackedlitertlmsettings : trackable
{
	std::string model_name;
	litert_lm_model_identity model_identity;
	std::string backend;
};

struct trackedlitertlmengine : trackable
{
	uint32_t settings_index = CONTAINER_INVALID_INDEX;
};

struct trackedlitertlmsession : trackable
{
	uint32_t engine_index = CONTAINER_INVALID_INDEX;
	uint32_t config_index = CONTAINER_INVALID_INDEX;
};

struct litert_lm_layer_runtime_state
{
	litert_lm_dispatch_table target_dispatch = {};
	void* library_handle = nullptr;
	trace_remap<LiteRtLmEngineSettings*, trackedlitertlmsettings> settings_index;
	trace_remap<LiteRtLmEngine*, trackedlitertlmengine> engine_index;
	trace_remap<LiteRtLmSessionConfig*, trackable> session_config_index;
	trace_remap<LiteRtLmSamplerParams*, trackable> sampler_params_index;
	trace_remap<LiteRtLmSession*, trackedlitertlmsession> session_index;
	trace_remap<LiteRtLmInputData*, trackable> input_data_index;
	trace_remap<LiteRtLmResponses*, trackable> responses_index;
	trace_remap<LiteRtLmConversationConfig*, trackable> conversation_config_index;
	trace_remap<LiteRtLmConversationOptionalArgs*, trackable> conversation_optional_args_index;
	trace_remap<LiteRtLmConversation*, trackable> conversation_index;
	trace_remap<LiteRtLmJsonResponse*, trackable> json_response_index;
	trace_remap<LiteRtLmEmbeddingEngineSettings*, trackedlitertlmsettings> embedding_settings_index;
	trace_remap<LiteRtLmEmbeddingEngine*, trackable> embedding_engine_index;
	trace_remap<LiteRtLmEmbeddingOptions*, trackable> embedding_options_index;
	trace_remap<LiteRtLmEmbeddingResponse*, trackable> embedding_response_index;
	std::unordered_map<VkInstance, PFN_vkGetInstanceProcAddr> bypassed_instances;
	std::unordered_map<VkDevice, PFN_vkGetDeviceProcAddr> bypassed_devices;
	std::atomic_uint_fast64_t api_calls { 0 };
	std::atomic_uint_fast32_t active_engines { 0 };
	std::atomic_uint_fast32_t active_settings { 0 };
	std::atomic_uint_fast32_t active_call_depth { 0 };
	std::atomic_bool initialized { false };
};

struct litert_lm_call_guard
{
	litert_lm_layer_runtime_state& state;

	litert_lm_call_guard(litert_lm_layer_runtime_state& _state) : state(_state)
	{
		state.active_call_depth.fetch_add(1, std::memory_order_acquire);
	}

	~litert_lm_call_guard()
	{
		state.active_call_depth.fetch_sub(1, std::memory_order_release);
	}
};

void ensure_litert_lm_dispatch(litert_lm_layer_runtime_state& state);

/// Per-thread controller
class EXPORT lava_file_writer : public file_writer
{
	lava_file_writer(const lava_file_writer&) = delete;
	lava_file_writer& operator=(const lava_file_writer&)= delete;

public:
	lava_file_writer(uint16_t _tid, lava_writer* _parent, bool _thread_barriers_active = true);
	~lava_file_writer();

	void new_frame(int global_frame) REQUIRES(frame_mutex);
	void set(const std::string& path) REQUIRES(frame_mutex);
	void capture_thread_name() { get_thread_name(thread_name); }
	inline int thread_index() const { return current.thread; }

	int prev_callno = -1; // for validation
	bool run = true;
	bool write_output = false;
	result_value use_result; // for post-processing to set which result to store

	memory_pool pool;
	lava_writer* parent;
	change_source current;

	VkDevice device = VK_NULL_HANDLE;
	VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
	VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
	VkFormat host_copy_format = VK_FORMAT_UNDEFINED;

	inline void write_api_command(uint16_t id);
	void begin_packet(uint8_t type);
	void end_packet();

	inline void write_VkAccelerationStructureNV(VkAccelerationStructureNV val) {} // TBD

	inline void write_handle(const trackable* t)
	{
		if (t)
		{
			assert(!t->is_state(trackable::states::uninitialized) && !t->is_state(trackable::states::destroyed));
			write_uint32_t(t->index);
			write_int8_t(t->last_modified.thread);
			write_uint32_t(t->last_modified.packet);
			DLOG3("%u : wrote handle idx=%u tid=%d packet=%u", current.thread, (unsigned)t->index, (int)t->last_modified.thread, (unsigned)t->last_modified.packet);
		}
		else
		{
			write_uint32_t(CONTAINER_NULL_VALUE);
			write_int8_t((int8_t)-1);
			write_uint32_t(0);
			DLOG3("%u : wrote a null handle", current.thread);
		}
	}

	void inject_thread_barrier() REQUIRES(frame_mutex);
	void write_thread_barrier(const std::vector<uint32_t>& packet_indices);

	/// Make other threads wait for us
	void push_thread_barriers();
	void activate_thread_barriers() { thread_barriers_active.store(true, std::memory_order_release); }

	std::atomic_bool pending_barrier { false };
	/// Pre-created post-processing writers stay inactive until their input thread emits output.
	std::atomic_bool thread_barriers_active { true };

	void self_test()
	{
		assert(parent != nullptr);
		file_writer::self_test();
	}

private:
	std::string mPath;
	std::vector<framedata> frames;
	std::vector<packet_checkpoint> packet_checkpoints;
	char thread_name[16];
	uint64_t checkpoint_chunk_offset = 0;
	uint64_t packet_start = 0;
	uint32_t* packet_size = nullptr;
	bool packet_open = false;
};

/// Top level singleton instance for the tracer.
class EXPORT lava_writer
{
public:
	lava_writer();
	~lava_writer();

	static lava_writer& instance();
	void set(const std::string& path);
	void ensure_started(const std::string& path);
	void set_output(const std::string& packed_path);
	void use_dense_output_handle_indices() { preserve_output_handle_indices = false; }
	template<typename T> uint32_t desired_output_handle_index(T handle) const
	{
		return write_output && preserve_output_handle_indices ? fake_index<T>(handle) : CONTAINER_INVALID_INDEX;
	}
	void bind_thread(unsigned index);
	void prepare_threads(unsigned count);
	Json::Value& json() REQUIRES(frame_mutex) { return mJson; }
	Json::Value& input_metadata() REQUIRES(frame_mutex) { return mInputMetadata; }
	Json::Value& input_tracking() REQUIRES(frame_mutex) { return mInputTracking; }
	lava_file_writer& file_writer();
	void serialize();
	void finish();
	bool claim_finalization();
	void release_finalization();
#ifdef VK_USE_PLATFORM_ANDROID_KHR
	void start_android_finish_monitor();
#endif

	int version_major() const { return LAVATUBE_VERSION_MAJOR; }
	int version_minor() const { return LAVATUBE_VERSION_MINOR; }
	int version_patch() const { return LAVATUBE_VERSION_PATCH; }

	void new_frame();

	std::atomic_int global_frame;
	std::atomic_uint_fast32_t active_vulkan_instances { 0 };
	trace_records records;
	opencl_layer_runtime_state opencl_layer;
	litert_lm_layer_runtime_state litert_lm_layer;
	bool run = true;
	bool write_output = false;
	// Importers use tracing callbacks to create a new trace and need their normal synchronization behavior.
	bool output_thread_barriers = false;

	trace_metadata meta GUARDED_BY(frame_mutex);

	// statistics
	uint64_t mem_allocated = 0;
	uint64_t mem_wasted = 0;

	char fakeUUID[VK_UUID_SIZE + 1];

	trace_data<lava_file_writer*> thread_streams;

	/// We cannot allow the app to map or unmap memory while we are scanning it
	lava::mutex memory_mutex;

	void self_test() const
	{
	}

private:
	void make_writer(unsigned index = UINT32_MAX, bool thread_barriers_active = true);

	std::string mPath;
	std::string mPack;
	VkuVulkanLibrary library = nullptr;
	Json::Value mJson GUARDED_BY(frame_mutex);
	Json::Value mInputMetadata GUARDED_BY(frame_mutex);
	Json::Value mInputTracking GUARDED_BY(frame_mutex);
	bool should_serialize = false;
	bool finalization_claimed GUARDED_BY(frame_mutex) = false;
	bool preserve_output_handle_indices = true;
#ifdef VK_USE_PLATFORM_ANDROID_KHR
	std::atomic<bool> android_finish_monitor_running = false;
	std::thread android_finish_monitor_thread;
#endif
};

void tool_write_vkCreateSurfaceKHR_packet(const surface_create_packet& packet, const char* name, lava_function_id id);
uint64_t write_object_update_packet(lava_file_writer& writer, const trackeddevice* device_data, trackedobject* object_data,
	uint64_t offset, const char* data, uint64_t size, VkMarkedOffsetsARM* markings = nullptr);

struct hardware_buffer_metadata
{
	uint32_t width;
	uint32_t height;
	uint32_t layers;
	uint32_t format;
	uint64_t usage;
	uint32_t stride;
	uint32_t rfu0;
	uint64_t rfu1;
	uint32_t bytes_per_pixel;
};

void tool_write_vkGetAndroidHardwareBufferPropertiesANDROID_packet(uint32_t device_index, const hardware_buffer_metadata& buffer,
	VkResult retval, VkStructureType properties_sType, const VkBaseOutStructure* properties_pNext, uint64_t allocation_size,
	uint32_t memory_type_bits);
void tool_write_vkGetMemoryAndroidHardwareBufferANDROID_packet(uint32_t device_index, VkStructureType info_sType,
	const VkBaseOutStructure* info_pNext, uint32_t memory_index, VkResult retval, const hardware_buffer_metadata& buffer);

inline void lava_file_writer::write_api_command(uint16_t id)
{
	device = VK_NULL_HANDLE;
	physicalDevice = VK_NULL_HANDLE;
	commandBuffer = VK_NULL_HANDLE;
	if ((!write_output || parent->output_thread_barriers) && pending_barrier.load(std::memory_order_relaxed))
	{
		frame_mutex.lock();
		inject_thread_barrier();
		pending_barrier.store(false, std::memory_order_relaxed);
		frame_mutex.unlock();
	}
	begin_packet(PACKET_VULKAN_API_CALL); // API call
	write_uint16_t(id); // API call name by id
	write_uint32_t(0); // reserved for future use
}

inline lava_file_writer& write_header(const char* funcname, lava_function_id id, bool thread_barrier = false)
{
	lava_writer& instance = lava_writer::instance();
	lava_file_writer& writer = instance.file_writer();
	if (thread_barrier && (!writer.write_output || instance.output_thread_barriers)) { frame_mutex.lock(); writer.inject_thread_barrier(); frame_mutex.unlock(); }
	writer.write_api_command(id);
	writer.current.call_id = id;
	writer.current.frame = instance.global_frame;
	DLOG("[t%02u %06u] Seq %s%s", writer.current.thread, writer.current.packet, funcname, thread_barrier ? " (prefaced by thread barrier)" : "");
	return writer;
}
