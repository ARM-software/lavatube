// Vulkan trace common code

#pragma once

#define LAVATUBE_VERSION_MAJOR 0
#define LAVATUBE_VERSION_MINOR 0
// Patch version 2 - Unhardcoded vkDestroySurfaceKHR
#define LAVATUBE_VERSION_PATCH 2

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include "vulkan/vulkan.h"
#include "util.h"
#include "rangetracking.h"
#include "vulkan_ext.h"
#include "containers.h"

#include "generated/util_auto.h"
#include "generated/vk_wrapper_auto.h"
#include "generated/opencl_auto.h"
#include "generated/litert_lm_auto.h"
#include "tracetooltests/tostring.h"

#include <map>
#include <unordered_set>
#include <list>
#include <memory>
#include <vulkan/vk_icd.h>
#include <type_traits>
#include <cstddef>

enum class opencl_kernel_arg_kind : uint8_t { unsupported, scalar, buffer, local };

// Basically just assuming this will be fixed in later versions of the standard and that existing
// implementations will continue doing the only sensible thing here.
#pragma GCC diagnostic ignored "-Winvalid-offsetof"

class lava_file_reader;
class lava_file_writer;
struct suballocator;

using lava_trace_func = PFN_vkVoidFunction;

#define LAVATUBE_VIRTUAL_QUEUE 0xbeefbeef

enum
{
	PACKET_FLAG_HAS_PNEXT = 0x1,
};

enum packet_type
{
	PACKET_VULKAN_API_CALL = 2,
	PACKET_THREAD_BARRIER = 3,
	PACKET_IMAGE_UPDATE = 4,
	PACKET_BUFFER_UPDATE = 5,
	PACKET_VULKANSC_API_CALL = 6,
	PACKET_TENSOR_UPDATE = 7,
	PACKET_IMAGE_UPDATE2 = 8,
	PACKET_BUFFER_UPDATE2 = 9,
	PACKET_JUMP = 10, // an instruction to jump to another trace file at given uncompressed offset
	PACKET_IMAGE_INITIALIZATION = 11,
	PACKET_BUFFER_INITIALIZATION = 12,
	PACKET_OPENCL_API_CALL = 13,
	PACKET_LITERT_LM_API_CALL = 14,
};

enum lava_tiling // generalize memory tiling
{
	TILING_OPTIMAL = VK_IMAGE_TILING_OPTIMAL,
	TILING_LINEAR = VK_IMAGE_TILING_LINEAR,
	TILING_DRM = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
};

struct memory_requirements
{
	VkMemoryRequirements requirements { 0 };
	VkMemoryPropertyFlags memory_flags { 0 };
	VkMemoryDedicatedRequirements dedicated { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS, nullptr };
	VkMemoryAllocateFlags allocate_flags { 0 };
};

struct address_rewrite
{
	VkMarkedOffsetsARM* markings = nullptr; // pointer content malloc'ed, free after second pass usage
	change_source source;
	VkObjectType object_type = VK_OBJECT_TYPE_UNKNOWN;
	uint32_t object_index = CONTAINER_NULL_VALUE;
	uint32_t stage_index = CONTAINER_NULL_VALUE;
};

struct address_rewrite_key
{
	uint32_t packet = UINT32_MAX;
	uint32_t frame = UINT32_MAX;
	uint8_t thread = UINT8_MAX;
	uint16_t call_id = UINT16_MAX;
	VkObjectType object_type = VK_OBJECT_TYPE_UNKNOWN;
	uint32_t object_index = CONTAINER_NULL_VALUE;
	uint32_t stage_index = CONTAINER_NULL_VALUE;

	bool operator==(const address_rewrite_key& other) const
	{
		return packet == other.packet && frame == other.frame && thread == other.thread && call_id == other.call_id
			&& object_type == other.object_type && object_index == other.object_index && stage_index == other.stage_index;
	}
};

struct address_rewrite_key_hash
{
	static uint64_t combine(uint64_t seed, uint64_t value)
	{
		return seed ^ (value + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2));
	}

	size_t operator()(const address_rewrite_key& key) const
	{
		uint64_t value = key.packet;
		value = combine(value, key.frame);
		value = combine(value, key.thread);
		value = combine(value, key.call_id);
		value = combine(value, static_cast<uint32_t>(key.object_type));
		value = combine(value, key.object_index);
		value = combine(value, key.stage_index);
		return static_cast<size_t>(value);
	}
};

class address_rewrite_accumulator
{
public:
	using iterator = std::vector<address_rewrite>::iterator;
	using const_iterator = std::vector<address_rewrite>::const_iterator;

	address_rewrite_accumulator() = default;
	address_rewrite_accumulator(const address_rewrite_accumulator&) = delete;
	address_rewrite_accumulator& operator=(const address_rewrite_accumulator&) = delete;

	void merge(const change_source& source, const VkMarkedOffsetsARM* markings, VkObjectType object_type,
		uint32_t object_index, uint32_t stage_index);
	std::vector<address_rewrite> take_entries();

	bool empty() const { return entries.empty(); }
	size_t size() const { return entries.size(); }
	address_rewrite& front() { return entries.front(); }
	const address_rewrite& front() const { return entries.front(); }
	iterator begin() { return entries.begin(); }
	iterator end() { return entries.end(); }
	const_iterator begin() const { return entries.begin(); }
	const_iterator end() const { return entries.end(); }

private:
	std::vector<address_rewrite> entries;
	ankerl::unordered_dense::map<address_rewrite_key, size_t, address_rewrite_key_hash> index;
};

struct descriptor_rewrite
{
	VkDescriptorType type = VK_DESCRIPTOR_TYPE_MAX_ENUM;
	std::vector<uint8_t> capture_bytes;
	std::vector<uint8_t> bytes;
	change_source source;
	bool has_buffer_address_info = false;
	VkDeviceAddress buffer_address = 0;
	VkDeviceSize buffer_range = 0;
	VkFormat buffer_format = VK_FORMAT_UNDEFINED;
};

struct descriptor_buffer_payload
{
	uint32_t buffer_index = CONTAINER_INVALID_INDEX;
	VkDeviceSize offset = 0;
	VkDescriptorType type = VK_DESCRIPTOR_TYPE_MAX_ENUM;
	std::vector<uint8_t> bytes;
};

struct callback_context
{
	lava_file_reader& reader;
	union
	{
		VkResult vkresult;
		uint32_t u32;
		uint64_t u64;
		VkDeviceAddress address;
		VkDeviceSize size;
		VkBool32 vkbool;
	} result;
	mutable uint32_t params_attachment_index = 0;
};

struct trackable
{
	uintptr_t magic = ICD_LOADER_MAGIC; // in case we want to pass this around as a vulkan object; must be first
	uint32_t index = UINT32_MAX;
	enum class states { uninitialized, initialized, created, destroyed };
	uint8_t state = (uint8_t)states::uninitialized;
	std::string name;
	trackable() {}
	change_source creation;
	change_source last_modified; // used by tracer to track thread synchronization dependencies and by post-processor
	change_source destroyed;

	bool is_state(states s) const { return (uint8_t)s == state; }
	void set_state(states s) { state = (uint8_t)s; }

	void enter_initialized() // call after initialized to transition state and verify contents
	{
		assert(is_state(states::uninitialized));
		set_state(states::initialized);
		self_test();
	}

	void enter_created() // tracer initializes and creates at same time, replayer does it in two steps
	{
		assert(is_state(states::initialized) || is_state(states::uninitialized));
		set_state(states::created);
		self_test();
	}

	void enter_destroyed()
	{
		assert(is_state(states::created));
		set_state(states::destroyed);
		self_test();
	}

	void self_test() const
	{
		// We assume child classes put their fields after parent classes. This is not guaranteed
		// by the standard. If this is not happening, we're in trouble, so assert on it.
		static_assert(offsetof(trackable, magic) == 0, "ICD loader magic must be at offset zero!");
		static_assert(std::is_standard_layout_v<trackable> == true); // only applies to base class

		assert(is_state(states::uninitialized) != (index != UINT32_MAX));
		if (is_state(states::created)) creation.self_test();
		if (is_state(states::created)) last_modified.self_test();
		if (is_state(states::destroyed)) destroyed.self_test();
	}
};

struct trackedobject;

struct trackedmemory : trackable
{
	using trackable::trackable; // inherit constructor
	VkMemoryPropertyFlags propertyFlags = 0;
	/// Current mappping offset
	VkDeviceSize offset = 0;
	/// Current mapping size
	VkDeviceSize size = 0;
	/// Total size
	VkDeviceSize allocationSize = 0;
	/// Sparse copy of entire memory object. Compare against it when diffing
	/// using the touched ranges below. We only do this for memory objects that
	/// are mapped at least once.
	char* clone = nullptr;
	/// Mapped memory area
	char* ptr = nullptr;
	/// If we use external memory, keep track of our allocation
	char* extmem = nullptr;
	/// Tracking all memory exposed to client through memory mapping.
	exposure exposed;
	/// Native handle of the memory
	VkDeviceMemory backing = VK_NULL_HANDLE;
	struct import_update
	{
		VkDeviceSize offset = 0;
		std::vector<char> data;
	};
	/// Memory contents received by an importer, retained for later bindings.
	std::vector<import_update> import_updates;

	/// Data structure used to track usage of Vulkan objects. We can use this to
	/// make sure we recreate them together again on replay if they are aliased.
	/// For now, this only supports 1-to-1 aliasing. Only used during capture.
	std::multimap<VkDeviceSize, trackedobject*> usage; // do not touch unless you hold the memory mutex

	void bind(trackedobject* obj);
	void unbind(trackedobject* obj);

	void self_test() const
	{
		static_assert(offsetof(trackedmemory, magic) == 0, "ICD loader magic must be at offset zero!"); \
		assert(backing != VK_NULL_HANDLE);
		assert(offset + size <= allocationSize);
		assert(exposed.span().last <= allocationSize);
		assert(allocationSize != VK_WHOLE_SIZE);
		trackable::self_test();
		assert(p__external_memory == 1 || extmem == nullptr);
	}
};

struct trackedphysicaldevice : trackable
{
	using trackable::trackable; // inherit constructor
	VkPhysicalDeviceType deviceType = VK_PHYSICAL_DEVICE_TYPE_MAX_ENUM;
	std::vector<VkQueueFamilyProperties> queueFamilyProperties;
	VkPhysicalDeviceMemoryProperties imported_memory_properties = {};
	bool has_imported_memory_properties = false;

	std::unordered_set<std::string> presented_device_extensions; // from tool to app
	std::unordered_set<std::string> supported_device_extensions; // supported in driver
	std::vector<VkExtensionProperties> device_extension_properties; // equal to presented set, but as vector and with version info
};

struct internal_buffer
{
	VkBuffer buffer = VK_NULL_HANDLE;
	VkDeviceMemory memory = VK_NULL_HANDLE;
	VkDeviceAddress device_address = 0;
	VkDeviceSize size = 0;
	VkBufferUsageFlags usage = 0;
	VkMemoryPropertyFlags memory_flags = 0;
};

struct trackeddevice : trackable
{
	enum class device_fault_backend : uint8_t { none, ext, khr };
	struct replay_submission
	{
		change_source source;
		uint32_t queue_index = CONTAINER_INVALID_INDEX;
		uint32_t fence_index = CONTAINER_INVALID_INDEX;
		std::vector<uint32_t> commandbuffer_indices;
	};

	using trackable::trackable; // inherit constructor
	struct command_pool_info
	{
		VkCommandPoolCreateFlags flags = 0;
		VkQueueFlags queue_flags = 0;
	};
	VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;

	/// capture only: Trust host to notify us about memory updates?
	bool explicit_host_updates = false;
	bool internally_synchronized_queues = false;

	/// Only used on replay
	suballocator* allocator = nullptr;

	std::unordered_set<std::string> requested_device_extensions; // from app to tool
	std::unordered_set<std::string> enabled_device_extensions; // from replay tool to driver
	device_fault_backend replay_device_fault_backend = device_fault_backend::none;
	bool replay_device_fault_reported = false;
	bool replay_device_address_binding_report_enabled = false;
	bool replay_aftermath_enabled = false;
	std::vector<replay_submission> replay_recent_submissions;
	bool shader_instrumentation_enabled = false;
	std::vector<VkShaderInstrumentationMetricDescriptionARM> shader_instrumentation_metrics;
	std::unordered_map<uint32_t, command_pool_info> replay_command_pools;
};

/// Anything that is bound to device memory should inherit from this structure.
struct trackedobject : trackable
{
	enum class states : uint8_t { uninitialized, initialized, created, destroyed, bound }; // must add new states at the end
	using trackable::trackable; // inherit constructor
	uint32_t parent_device_index = UINT32_MAX;
	VkDeviceMemory backing = VK_NULL_HANDLE;
	uint32_t backing_index = UINT32_MAX; // capture memory index, persisted for replay alias planning
	VkDeviceSize size = 0;
	VkDeviceSize offset = 0; // our offset into our backing memory
	VkMemoryRequirements req = {};
	memory_requirements reqs;
	VkObjectType object_type = VK_OBJECT_TYPE_UNKNOWN;
	uint64_t written = 0; // bytes written out for this object
	uint32_t updates = 0; // number of times it was updated
	bool accessible = false; // whether our backing memory is host visible and understandable
	bool dedicated_allocation = false; // whether we do or will reside in dedicated memory; set on device creation
	/// Do we alias another object in memory? if we alias 1-to-1, both point to each other, otherwise only the child points to
	/// the parent object.
	VkObjectType alias_type = VK_OBJECT_TYPE_UNKNOWN;
	uint32_t alias_index = UINT32_MAX;
	VkDeviceAddress device_address = 0;
	VkDeviceAddress capture_device_address = 0;
	VkMemoryPropertyFlags memory_flags = 0;
	lava_tiling tiling = TILING_LINEAR; // linear is the default

	/// Data structure used to track the host write source for our data. Only used during post-processing.
	host_write_regions source;

	bool is_state(states s) const { return (uint8_t)s == state; }
	void set_state(states s) { state = (uint8_t)s; }

	void enter_bound()
	{
		assert(is_state(states::created));
		set_state(states::bound);
		self_test();
	}

	void enter_destroyed() // must override to allow exit from bound
	{
		assert(is_state(states::created) || is_state(states::bound));
		set_state(states::destroyed);
		self_test();
	}

	void self_test() const
	{
		static_assert(offsetof(trackedobject, magic) == 0, "ICD loader magic must be at offset zero!"); \
		if (is_state(states::bound)) assert(backing != VK_NULL_HANDLE);
		if (is_state(states::bound)) assert(parent_device_index != UINT32_MAX);
		assert(object_type != VK_OBJECT_TYPE_UNKNOWN);
		assert(size != VK_WHOLE_SIZE);
		trackable::self_test();
	}
};

struct trackedshadermodule : trackable
{
	using trackable::trackable; // inherit constructor
	uint32_t device_index = UINT32_MAX;
	bool enables_device_address = false;
	size_t size = 0;
	std::vector<uint32_t> code; // only for replayer
};

struct trackedbuffer : trackedobject
{
	using trackedobject::trackedobject; // inherit constructor
	VkBufferCreateFlags flags = VK_BUFFER_CREATE_FLAG_BITS_MAX_ENUM;
	VkSharingMode sharingMode = VK_SHARING_MODE_MAX_ENUM;
	VkBufferUsageFlags usage = VK_BUFFER_USAGE_FLAG_BITS_MAX_ENUM;
	VkBufferUsageFlags2 usage2 = 0;
	std::vector<uint32_t> queue_family_indices;
	bool is_image_source = false;
	std::vector<VkFormat> image_source_formats;
	uint64_t update_bytes = 0;
	std::vector<uint32_t> copied_to_buffers;

	void self_test() const
	{
		static_assert(offsetof(trackedbuffer, magic) == 0, "ICD loader magic must be at offset zero!");
		assert(flags != VK_BUFFER_CREATE_FLAG_BITS_MAX_ENUM);
		assert(sharingMode != VK_SHARING_MODE_MAX_ENUM);
		assert(usage != VK_BUFFER_USAGE_FLAG_BITS_MAX_ENUM);
		assert(object_type == VK_OBJECT_TYPE_BUFFER);
		if (is_state(states::bound)) assert(size != 0);
		trackedobject::self_test();
	}
};

struct trackedtensor : trackedobject
{
	using trackedobject::trackedobject; // inherit constructor
	VkTensorCreateFlagsARM flags = VK_TENSOR_TILING_MAX_ENUM_ARM;
	VkSharingMode sharingMode = VK_SHARING_MODE_MAX_ENUM;
	VkFormat format = VK_FORMAT_MAX_ENUM;
	std::vector<int64_t> dimensions;
	std::vector<int64_t> strides;
	VkTensorUsageFlagsARM usage = 0;

	void self_test() const
	{
		static_assert(offsetof(trackedtensor, magic) == 0, "ICD loader magic must be at offset zero!");
		assert(flags != VK_TENSOR_TILING_MAX_ENUM_ARM);
		assert(format != VK_FORMAT_MAX_ENUM);
		assert(sharingMode != VK_SHARING_MODE_MAX_ENUM);
		assert(object_type == VK_OBJECT_TYPE_TENSOR_ARM);
		if (is_state(states::bound)) assert(size != 0);
		trackedobject::self_test();
	}
};

struct trackedtensorview : trackable
{
	using trackable::trackable; // inherit constructor
	VkTensorARM tensor = VK_NULL_HANDLE;
	uint32_t tensor_index = CONTAINER_INVALID_INDEX;
	VkFormat format = VK_FORMAT_UNDEFINED;
	VkTensorViewCreateFlagsARM flags = (VkTensorViewCreateFlagsARM)0;

	void self_test() const
	{
		static_assert(offsetof(trackedtensorview, magic) == 0, "ICD loader magic must be at offset zero!");
		assert(tensor != VK_NULL_HANDLE);
		assert(tensor_index != CONTAINER_INVALID_INDEX);
		assert(format != VK_FORMAT_UNDEFINED);
		trackable::self_test();
	}
};

struct datagraph_pipeline_session_binding
{
	VkDataGraphPipelineSessionBindPointARM bind_point = VK_DATA_GRAPH_PIPELINE_SESSION_BIND_POINT_MAX_ENUM_ARM;
	uint32_t object_index = CONTAINER_INVALID_INDEX;
	memory_requirements reqs;
	VkMemoryPropertyFlags memory_flags = 0;
	VkDeviceMemory backing = VK_NULL_HANDLE;
	VkDeviceSize offset = 0;
	bool dedicated_allocation = false;

	void self_test() const
	{
		assert(bind_point != VK_DATA_GRAPH_PIPELINE_SESSION_BIND_POINT_MAX_ENUM_ARM);
		assert(object_index != CONTAINER_INVALID_INDEX);
		if (reqs.requirements.size != 0) assert(reqs.requirements.alignment != 0);
	}
};

struct trackeddatagraphpipelinesession : trackedobject
{
	using trackedobject::trackedobject; // inherit constructor
	VkDataGraphPipelineSessionCreateFlagsARM flags = UINT64_MAX; // 64bit flag
	uint32_t pipeline_index = CONTAINER_INVALID_INDEX;
	std::vector<datagraph_pipeline_session_binding> bindings;

	datagraph_pipeline_session_binding& get_binding(VkDataGraphPipelineSessionBindPointARM bind_point, uint32_t object_index)
	{
		for (auto& binding : bindings)
		{
			if (binding.bind_point == bind_point && binding.object_index == object_index) return binding;
		}
		bindings.push_back({ bind_point, object_index });
		return bindings.back();
	}

	const datagraph_pipeline_session_binding* find_binding(VkDataGraphPipelineSessionBindPointARM bind_point, uint32_t object_index) const
	{
		for (const auto& binding : bindings)
		{
			if (binding.bind_point == bind_point && binding.object_index == object_index) return &binding;
		}
		return nullptr;
	}

	void self_test() const
	{
		static_assert(offsetof(trackeddatagraphpipelinesession, magic) == 0, "ICD loader magic must be at offset zero!");
		assert(flags != UINT64_MAX);
		assert(pipeline_index != CONTAINER_INVALID_INDEX);
		assert(object_type == VK_OBJECT_TYPE_DATA_GRAPH_PIPELINE_SESSION_ARM);
		for (const auto& binding : bindings) binding.self_test();
		trackedobject::self_test();
	}
};

struct shader_stage
{
	uint32_t index = CONTAINER_INVALID_INDEX; // our position in our local array of stages
	uint64_t unique_index = UINT64_MAX; // something unique to identify this shader
	uint32_t device_index = CONTAINER_INVALID_INDEX; // device we belong to
	uint32_t shader_module_index = CONTAINER_INVALID_INDEX; // shader module we got it from, if any
	VkPipelineShaderStageCreateFlags flags = VK_PIPELINE_SHADER_STAGE_CREATE_FLAG_BITS_MAX_ENUM;
	VkShaderStageFlagBits stage = VK_SHADER_STAGE_FLAG_BITS_MAX_ENUM;
	VkShaderModule module = VK_NULL_HANDLE;
	std::string name;
	std::vector<uint32_t> code; // raw SPIR-V when sourced from VK_EXT_shader_object or maintenance 5
	bool enables_device_address = false;
	std::vector<VkSpecializationMapEntry> specialization_constants;
	std::vector<char> specialization_data;
	host_write_regions specialization_sources;
	bool specialization_sources_valid = false;
	VkObjectType specialization_source_object_type = VK_OBJECT_TYPE_UNKNOWN;
	uint32_t specialization_source_object_index = CONTAINER_NULL_VALUE;
	uint32_t specialization_source_stage_index = CONTAINER_NULL_VALUE;
	uint32_t calls = 0; // numbere of times this shader was called
	uint64_t total_run_time_ns = 0;
	uint64_t slowest_run_time_ns = 0;

	void self_test() const // use with post-processing only
	{
		assert(index != CONTAINER_INVALID_INDEX);
		assert(device_index != CONTAINER_INVALID_INDEX);
		assert(unique_index != UINT64_MAX);
	}
};

struct trackedshaderobject : trackable
{
	using trackable::trackable; // inherit constructor
	VkShaderCreateFlagsEXT flags = VK_SHADER_CREATE_FLAG_BITS_MAX_ENUM_EXT;
	shader_stage stage;
};

struct trackedsurface : trackable
{
	using trackable::trackable; // inherit constructor
	// initial values
	uint32_t width = 0;
	uint32_t height = 0;
	int32_t x = 0;
	int32_t y = 0;

	void self_test() const
	{
		static_assert(offsetof(trackedsurface, magic) == 0, "ICD loader magic must be at offset zero!");
		trackable::self_test();
	}
};

struct trackedaccelerationstructure : trackedobject
{
	using trackedobject::trackedobject; // inherit constructor
	VkBuffer buffer = VK_NULL_HANDLE;
	uint32_t buffer_index = CONTAINER_INVALID_INDEX;
	VkAccelerationStructureTypeKHR type = VK_ACCELERATION_STRUCTURE_TYPE_MAX_ENUM_KHR;
	VkDeviceSize offset = 0;
	VkAccelerationStructureCreateFlagsKHR flags = VK_ACCELERATION_STRUCTURE_CREATE_FLAG_BITS_MAX_ENUM_KHR;
	internal_buffer replay_storage;

	void self_test() const
	{
		static_assert(offsetof(trackedaccelerationstructure, magic) == 0, "ICD loader magic must be at offset zero!");
		assert(buffer != VK_NULL_HANDLE || buffer_index != CONTAINER_INVALID_INDEX || replay_storage.buffer != VK_NULL_HANDLE);
		assert(type != VK_ACCELERATION_STRUCTURE_TYPE_MAX_ENUM_KHR);
		assert(object_type == VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR);
	}
};

struct trackedimage : trackedobject
{
	using trackedobject::trackedobject; // inherit constructor
	VkImageUsageFlags usage = VK_IMAGE_USAGE_FLAG_BITS_MAX_ENUM;
	VkSharingMode sharingMode = VK_SHARING_MODE_MAX_ENUM;
	VkImageType imageType = VK_IMAGE_TYPE_MAX_ENUM;
	VkImageCreateFlags flags = VK_IMAGE_CREATE_FLAG_BITS_MAX_ENUM;
	VkFormat format = VK_FORMAT_MAX_ENUM;
	bool is_swapchain_image = false;
	VkImageLayout initialLayout = VK_IMAGE_LAYOUT_MAX_ENUM;
	VkImageLayout currentLayout = VK_IMAGE_LAYOUT_MAX_ENUM;
	VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_FLAG_BITS_MAX_ENUM;
	VkExtent3D extent {};
	uint32_t mipLevels = 0;
	uint32_t arrayLayers = 0;

	void self_test() const
	{
		static_assert(offsetof(trackedimage, magic) == 0, "ICD loader magic must be at offset zero!");
		assert(samples != VK_SAMPLE_COUNT_FLAG_BITS_MAX_ENUM || is_swapchain_image);
		assert(samples != 0);
		assert(usage != VK_IMAGE_USAGE_FLAG_BITS_MAX_ENUM);
		assert(sharingMode != VK_SHARING_MODE_MAX_ENUM);
		assert(imageType != VK_IMAGE_TYPE_MAX_ENUM);
		assert(flags != VK_IMAGE_CREATE_FLAG_BITS_MAX_ENUM);
		assert(format != VK_FORMAT_MAX_ENUM);
		assert(initialLayout != VK_IMAGE_LAYOUT_MAX_ENUM);
		assert(currentLayout != VK_IMAGE_LAYOUT_MAX_ENUM);
		assert(object_type == VK_OBJECT_TYPE_IMAGE);
		trackedobject::self_test();
	}
};

struct trackedimageview : trackable
{
	using trackable::trackable; // inherit constructor
	VkImage image = VK_NULL_HANDLE;
	uint32_t image_index = CONTAINER_INVALID_INDEX;
	VkImageSubresourceRange subresourceRange = {};
	VkFormat format = VK_FORMAT_UNDEFINED;
	VkImageViewType viewType = (VkImageViewType)0;
	VkComponentMapping components = {};
	VkImageViewCreateFlags flags = (VkImageViewCreateFlags)0;

	void self_test() const
	{
		static_assert(offsetof(trackedimageview, magic) == 0, "ICD loader magic must be at offset zero!");
		assert(image != VK_NULL_HANDLE);
		assert(image_index != CONTAINER_INVALID_INDEX);
		assert(format != VK_FORMAT_UNDEFINED);
		trackable::self_test();
	}
};

struct trackedbufferview : trackable
{
	using trackable::trackable; // inherit constructor
	VkBuffer buffer = VK_NULL_HANDLE;
	uint32_t buffer_index = CONTAINER_INVALID_INDEX;
	VkDeviceSize offset = 0;
	VkDeviceSize range = VK_WHOLE_SIZE;
	VkFormat format = VK_FORMAT_UNDEFINED;
	VkBufferViewCreateFlags flags = (VkBufferViewCreateFlags)0;

	void self_test() const
	{
		static_assert(offsetof(trackedbufferview, magic) == 0, "ICD loader magic must be at offset zero!");
		assert(buffer != VK_NULL_HANDLE);
		assert(buffer_index != CONTAINER_INVALID_INDEX);
		assert(format != VK_FORMAT_UNDEFINED);
		trackable::self_test();
	}
};

struct trackedswapchain : trackable
{
	using trackable::trackable; // inherit constructor
	VkSwapchainCreateInfoKHR info = {};

	void self_test() const
	{
		static_assert(offsetof(trackedswapchain, magic) == 0, "ICD loader magic must be at offset zero!");
		assert(info.sType == VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);
		trackable::self_test();
	}
};

struct trackedswapchain_replay : trackedswapchain
{
	using trackedswapchain::trackedswapchain; // inherit constructor
	std::vector<VkImage> pSwapchainImages;
	VkSwapchainKHR swapchain = VK_NULL_HANDLE;
	uint32_t next_swapchain_image = 0;
	uint32_t next_stored_image = 0;
	uint32_t presented_trace_slot = CONTAINER_INVALID_INDEX;
	std::vector<uint32_t> acquired_real_image_indices;
	std::vector<VkImage> virtual_images;
	std::vector<VkCommandBuffer> virtual_cmdbuffers;
	VkCommandPool virtual_cmdpool = VK_NULL_HANDLE;
	std::vector<VkSemaphore> virtual_semaphores;
	VkImageCopy virtual_image_copy_region = {};
	VkImageBlit virtual_image_blit_region = {};
	std::vector<VkFence> virtual_fences;
	std::vector<bool> inflight; // is this entry in use already
	VkFormat real_image_format = VK_FORMAT_UNDEFINED;
	VkColorSpaceKHR real_image_color_space = VK_COLOR_SPACE_MAX_ENUM_KHR;
	VkExtent2D real_image_extent = {};
	VkImageUsageFlags real_image_usage = 0;
	uint32_t real_min_image_count = 0;
	VkPresentModeKHR real_present_mode = VK_PRESENT_MODE_MAX_ENUM_KHR;
	VkSurfaceTransformFlagBitsKHR real_pre_transform = VK_SURFACE_TRANSFORM_FLAG_BITS_MAX_ENUM_KHR;
	bool virtual_present_uses_blit = false;
	bool initialized = false;
	VkDevice device = VK_NULL_HANDLE;

	void self_test() const
	{
		static_assert(offsetof(trackedswapchain_replay, magic) == 0, "ICD loader magic must be at offset zero!");
		if (!initialized) return;
		assert(swapchain != VK_NULL_HANDLE);
		assert(real_image_format != VK_FORMAT_UNDEFINED);
		assert(real_image_color_space != VK_COLOR_SPACE_MAX_ENUM_KHR);
		assert(real_image_extent.width > 0 && real_image_extent.height > 0);
		assert(real_min_image_count > 0);
		assert(real_present_mode != VK_PRESENT_MODE_MAX_ENUM_KHR);
		if (p__virtualswap)
		{
			assert(virtual_cmdpool != VK_NULL_HANDLE);
			assert(virtual_semaphores.size() == pSwapchainImages.size());
			for (const auto& v : virtual_semaphores) { assert(v != VK_NULL_HANDLE); (void)v; }
			for (const auto& v : virtual_cmdbuffers) { assert(v != VK_NULL_HANDLE); (void)v; }
			for (const auto& v : virtual_images) { assert(v != VK_NULL_HANDLE); (void)v; }
			for (const auto& v : virtual_fences) { assert(v != VK_NULL_HANDLE); (void)v; }
		}
		trackedswapchain::self_test();
	}
};

struct trackedfence : trackable
{
	using trackable::trackable; // inherit constructor
	VkFenceCreateFlags flags = (VkFenceCreateFlags)0;
	std::vector<uint32_t> replay_pending_commandbuffers;
	change_source replay_last_submit_source;
	bool replay_last_submit_source_valid = false;

	// tracer only
	int fence_delay_until_frame = -1;
};

struct trackedsemaphore : trackable
{
	using trackable::trackable; // inherit constructor
	std::map<int, int> replay_fd_map;

	void self_test() const
	{
		static_assert(offsetof(trackedsemaphore, magic) == 0, "ICD loader magic must be at offset zero!");
		trackable::self_test();
	}
};

struct raytracing_group // post-processor only
{
	VkRayTracingShaderGroupTypeKHR type = VK_RAY_TRACING_SHADER_GROUP_TYPE_MAX_ENUM_KHR;
	uint32_t general_shader = VK_SHADER_UNUSED_KHR;
	uint32_t closest_hit_shader = VK_SHADER_UNUSED_KHR;
	uint32_t any_hit_shader = VK_SHADER_UNUSED_KHR;
	uint32_t intersection_shader = VK_SHADER_UNUSED_KHR;
};

struct trackedpipeline : trackable
{
	using trackable::trackable; // inherit constructor
	uint32_t device_index = UINT32_MAX;
	VkPipelineBindPoint type = VK_PIPELINE_BIND_POINT_MAX_ENUM;
	VkPipelineCreateFlags flags = 0;
	VkPipelineCreateFlags2 flags2 = 0;
	VkPipelineCache cache = VK_NULL_HANDLE;
	bool enables_device_address = false; // capture only
	std::vector<shader_stage> shader_stages; // only set for postprocessing
	std::vector<raytracing_group> raytracing_groups; // only set for ray tracing pipelines
	uint32_t raytracing_group_count = 0;
	uint32_t raytracing_group_handle_size = 0;
	std::vector<std::byte> raytracing_group_handles;
	uint32_t raytracing_group_handle_size_replay = 0;
	std::vector<std::byte> raytracing_group_handles_replay;
	bool raytracing_group_handles_capture_replay = false;

	void self_test() const
	{
		static_assert(offsetof(trackedpipeline, magic) == 0, "ICD loader magic must be at offset zero!");
		assert(type != VK_PIPELINE_BIND_POINT_MAX_ENUM);
		trackable::self_test();
	}
};

struct trackedpipelinelayout : trackable
{
	using trackable::trackable; // inherit constructor
	uint32_t push_constant_space_used = 0;
	VkPipelineLayoutCreateFlags flags = 0;
	std::vector<VkDescriptorSetLayout> layouts;
	std::vector<uint32_t> layout_indices;

	uint32_t descriptor_set_layout_count() const
	{
		return layout_indices.size() > layouts.size() ? layout_indices.size() : layouts.size();
	}

	void self_test() const
	{
		trackable::self_test();
	}
};

struct trackedcommand // does _not_ inherit trackable
{
	struct compute_dispatch
	{
		lava_function_id command = VKCMDDISPATCH;
		VkDispatchIndirectCommand groups = { 1, 1, 1 };
		VkDispatchIndirectCommand base = {};
		uint32_t buffer_index = CONTAINER_INVALID_INDEX;
		VkDeviceSize offset = 0;
		VkDeviceAddress address = 0;
	};
	enum trace_rays_mode
	{
		TRACE_RAYS_DIRECT = 0,
		TRACE_RAYS_INDIRECT = 1,
		TRACE_RAYS_INDIRECT2 = 2,
	};

	lava_function_id id;
	change_source source;
	compute_dispatch dispatch;
	union data
	{
		struct bind_descriptorsets
		{
			VkPipelineBindPoint pipelineBindPoint;
			VkPipelineLayout layout;
			uint32_t firstSet;
			uint32_t descriptorSetCount;
			uint32_t* pDescriptorSets; // indices
			uint32_t dynamicOffsetCount;
			uint32_t* pDynamicOffsets;
		} bind_descriptorsets;
		struct bind_descriptor_buffers_ext
		{
			uint32_t bufferCount;
			VkDeviceAddress* addresses;
			VkBufferUsageFlags* usages;
		} bind_descriptor_buffers_ext;
		struct set_descriptor_buffer_offsets_ext
		{
			VkPipelineBindPoint pipelineBindPoint;
			VkPipelineLayout layout;
			uint32_t firstSet;
			uint32_t setCount;
			uint32_t* pBufferIndices;
			VkDeviceSize* pOffsets;
		} set_descriptor_buffer_offsets_ext;
		struct push_descriptorset
		{
			VkPipelineBindPoint pipelineBindPoint;
			VkPipelineLayout layout;
			uint32_t set;
			uint32_t descriptorWriteCount;
			VkWriteDescriptorSet* pDescriptorWrites;
		} push_descriptorset;
		struct bind_pipeline
		{
			VkPipelineBindPoint pipelineBindPoint;
			uint32_t pipeline_index;
		} bind_pipeline;
		struct push_constants
		{
			uint32_t offset;
			uint32_t size;
			char* values;
		} push_constants;
		struct update_buffer
		{
			uint32_t offset;
			uint32_t size;
			uint32_t buffer_index;
			char* values;
		} update_buffer;
		struct fill_buffer
		{
			VkDeviceSize offset;
			VkDeviceSize size;
			uint32_t buffer_index;
			uint32_t value;
		} fill_buffer;
		struct copy_buffer
		{
			uint32_t src_buffer_index;
			uint32_t dst_buffer_index;
			uint32_t regionCount;
			VkBufferCopy* pRegions;
		} copy_buffer;
		struct bind_shaders_ext
		{
			uint32_t stageCount;
			VkShaderStageFlagBits* shader_types;
			uint32_t* shader_objects;
		} bind_shaders_ext;
		struct execute_commands
		{
			uint32_t commandBufferCount;
			uint32_t* command_buffer_indices;
		} execute_commands;
		struct dispatch_data_graph
		{
			uint32_t session_index;
			VkDataGraphPipelineDispatchFlagsARM flags;
		} dispatch_data_graph;
		struct trace_rays
		{
			uint32_t mode;
			VkStridedDeviceAddressRegionKHR raygen;
			VkStridedDeviceAddressRegionKHR miss;
			VkStridedDeviceAddressRegionKHR hit;
			VkStridedDeviceAddressRegionKHR callable;
			uint32_t width;
			uint32_t height;
			uint32_t depth;
			VkDeviceAddress indirect_device_address;
		} trace_rays;
		struct build_acceleration_structures
		{
			uint32_t instance_count;
			VkDeviceAddress* instance_addresses;
			VkDeviceSize* primitive_offsets;
			uint32_t* primitive_counts;
			VkDeviceAddress* indirect_range_addresses;
		} build_acceleration_structures;
	} data;
	bool trace_rays_valid = false;
};

struct trackedcmdbuffer : trackable
{
	using trackable::trackable; // inherit constructor
	VkDevice device = VK_NULL_HANDLE;
	uint32_t device_index = CONTAINER_INVALID_INDEX;
	VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
	uint32_t pool_index = CONTAINER_INVALID_INDEX;
	std::list<trackedcommand> commands; // track select commands for later processing
	bool pending_raytracing_marker = false; // internal: prevent duplicate raytracing command markers
	internal_buffer scratch_buffer;
	std::vector<internal_buffer> replay_scratch_buffers;
	VkCommandBufferUsageFlags replay_begin_flags = 0;
	VkQueue replay_submit_queue = VK_NULL_HANDLE;
	uint32_t replay_submit_fence_index = CONTAINER_INVALID_INDEX;
	bool replay_pending = false;
	std::vector<uint32_t> replay_secondary_commandbuffers;
	change_source replay_last_submit_source;
	bool replay_last_submit_source_valid = false;
	uint32_t bound_raytracing_pipeline_index = CONTAINER_INVALID_INDEX;
	int shader_command_count = 0;
	int renderpass_count = 0;
	int nesting = 0; // current nesting of scoped commands (replay only)
	struct raytracing_sbt_use
	{
		uint32_t pipeline_index = CONTAINER_INVALID_INDEX;
		VkStridedDeviceAddressRegionKHR raygen = {};
		VkStridedDeviceAddressRegionKHR miss = {};
		VkStridedDeviceAddressRegionKHR hit = {};
		VkStridedDeviceAddressRegionKHR callable = {};
	};
	std::vector<raytracing_sbt_use> raytracing_sbt_uses;
	struct raytracing_instance_use
	{
		VkDeviceAddress device_address = 0;
		VkDeviceSize primitive_offset = 0;
		uint32_t primitive_count = 0;
	};
	std::vector<raytracing_instance_use> raytracing_instance_uses;
	struct shader_instrumentation_block
	{
		VkShaderInstrumentationMetricDataHeaderARM header = {};
		std::vector<uint64_t> values;
	};
	struct shader_instrumentation_probe
	{
		VkShaderInstrumentationARM handle = VK_NULL_HANDLE;
		change_source source;
		bool cached = false;
		std::vector<shader_instrumentation_block> blocks;
	};
	struct shader_instrumentation_session
	{
		bool detailed = false;
		bool recording = false;
		bool submitted = false;
		bool live = true;
		std::vector<shader_instrumentation_probe> probes;
	};
	std::vector<shader_instrumentation_session> shader_instrumentation_sessions;
	struct nvidia_checkpoint_marker
	{
		change_source source;
		uint32_t session_id = 0;
		uint32_t ordinal = 0;
		bool before = false;
		std::string label;
	};
	struct nvidia_marker_session
	{
		uint32_t id = 0;
		uint8_t placement = 0;
		uint32_t next_ordinal = 0;
		bool recording = false;
		std::list<nvidia_checkpoint_marker> markers;
		std::vector<std::string> as_build_diagnostics;
		std::vector<std::string> instance_fixup_diagnostics;
	};
	// Command-buffer metadata is stored by value, so keep its diagnostic lock stable across moves.
	std::shared_ptr<lava::mutex> nvidia_marker_mutex { std::make_shared<lava::mutex>() };
	std::vector<nvidia_marker_session> nvidia_marker_sessions;

	void self_test() const
	{
		static_assert(offsetof(trackedcmdbuffer, magic) == 0, "ICD loader magic must be at offset zero!");
		assert(device != VK_NULL_HANDLE);
		assert(physicalDevice != VK_NULL_HANDLE);
		assert(pool_index != CONTAINER_INVALID_INDEX);
		assert(device_index != CONTAINER_INVALID_INDEX);
		trackable::self_test();
	}
};

struct trackedcmdbuffer_trace : trackedcmdbuffer
{
	using trackedcmdbuffer::trackedcmdbuffer; // inherit constructor
	VkCommandPool pool = VK_NULL_HANDLE;
	VkCommandBufferLevel level = VK_COMMAND_BUFFER_LEVEL_MAX_ENUM;
	struct
	{
		trackedbuffer* buffer_data = nullptr;
		VkDeviceSize offset = 0;
		VkIndexType indexType = VK_INDEX_TYPE_MAX_ENUM; // VK_INDEX_TYPE_UINT16, VK_INDEX_TYPE_UINT32 or VK_INDEX_TYPE_UINT8_EXT
	} indexBuffer;
	std::unordered_map<trackedobject*, exposure> touched; // track memory updates
	bool uses_device_address_shader = false;

	void touch_index_buffer(VkDeviceSize firstIndex, VkDeviceSize indexCount)
	{
		VkDeviceSize size = indexCount;
		VkDeviceSize multiplier = 1;

		if (indexBuffer.indexType == VK_INDEX_TYPE_UINT16) multiplier = 2;
		else if (indexBuffer.indexType == VK_INDEX_TYPE_UINT32) multiplier = 4;

		VkDeviceSize offset = indexBuffer.offset + firstIndex * multiplier;

		if (size == VK_WHOLE_SIZE) size = indexBuffer.buffer_data->size - offset; // indirect indexed draw
		else size *= multiplier;

		assert(offset + size <= indexBuffer.buffer_data->size);
		touch(indexBuffer.buffer_data, offset, size, __LINE__);
	}

	void touch(trackedobject* data, VkDeviceSize offset, VkDeviceSize size, unsigned line = 0)
	{
		if (!data->accessible) return;
		if (size == VK_WHOLE_SIZE) size = data->size - offset;
		touched[data].add_os(offset, size);
	}

	void touch_merge(const std::unordered_map<trackedobject*, exposure>& other)
	{
		for (const auto& pair : other)
		{
			if (touched.count(pair.first) > 0) for (auto& r : pair.second.list()) touched[pair.first].add(r.first, r.last); // merge in
			else touched[pair.first] = pair.second; // just insert
		}
	}

	void self_test() const
	{
		static_assert(offsetof(trackedcmdbuffer_trace, magic) == 0, "ICD loader magic must be at offset zero!");
		for (const auto& pair : touched) { assert(pair.first->accessible); pair.first->self_test(); pair.second.self_test(); }
		assert(pool != VK_NULL_HANDLE);
		assert(device != VK_NULL_HANDLE);
		assert(physicalDevice != VK_NULL_HANDLE);
		assert(pool_index != CONTAINER_INVALID_INDEX);
		assert(level != VK_COMMAND_BUFFER_LEVEL_MAX_ENUM);
		assert(nesting == 0);
		trackedcmdbuffer::self_test();
	}
};

struct buffer_access
{
	trackedbuffer* buffer_data = nullptr;
	VkDeviceSize offset = 0;
	VkDeviceSize size = 0; // not sure if we need this
};

struct image_access
{
	trackedimage* image_data = nullptr;
	VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
};

static inline uint64_t descriptor_binding_slot(uint32_t binding, uint32_t array_index)
{
	return (uint64_t(binding) << 32) | array_index;
}

static inline uint32_t descriptor_binding_slot_binding(uint64_t slot)
{
	return uint32_t(slot >> 32);
}

static inline uint32_t descriptor_binding_slot_array_index(uint64_t slot)
{
	return uint32_t(slot);
}

struct trackeddescriptorsetlayout : trackable
{
	using trackable::trackable; // inherit constructor
	VkDeviceSize size = 0;
	std::unordered_map<int, VkDeviceSize> offsets;
	std::unordered_map<uint32_t, VkDescriptorType> binding_types;
	std::unordered_map<uint32_t, uint32_t> binding_counts;
};

struct trackeddescriptorset : trackable
{
	using trackable::trackable; // inherit constructor
	uint32_t pool_index = CONTAINER_INVALID_INDEX;
	VkDescriptorPool pool = VK_NULL_HANDLE;

	// postprocess only
	std::map<uint64_t, buffer_access> bound_buffers; // binding<<32 | array index to buffer access
	std::map<uint64_t, image_access> bound_images; // binding<<32 | array index to image access
	std::map<uint64_t, uint64_t> bound_opaque_descriptors; // binding<<32 | array index to opaque descriptor payload
	std::map<uint64_t, VkDescriptorBufferInfo> dynamic_buffers; // binding<<32 | array index, resolved on bind

	void self_test() const
	{
		static_assert(offsetof(trackeddescriptorset, magic) == 0, "ICD loader magic must be at offset zero!");
		assert(pool != VK_NULL_HANDLE);
		assert(pool != VK_NULL_HANDLE);
		assert(pool_index != CONTAINER_INVALID_INDEX);
		trackable::self_test();
	}
};

struct trackeddescriptorset_trace : trackeddescriptorset
{
	using trackeddescriptorset::trackeddescriptorset; // inherit constructor
	std::unordered_map<trackedobject*, exposure> touched; // track memory updates
	std::map<uint64_t, VkDescriptorBufferInfo> dynamic_buffers; // binding<<32 | array index, resolved on bind

	void touch(trackedobject* data, VkDeviceSize offset, VkDeviceSize size, unsigned line = 0)
	{
		if (!data->accessible) return;
		if (size == VK_WHOLE_SIZE) size = data->size - offset;
		touched[data].add_os(offset, size);
	}

	void self_test() const
	{
		static_assert(offsetof(trackeddescriptorset_trace, magic) == 0, "ICD loader magic must be at offset zero!");
		for (const auto& pair : touched) { pair.first->self_test(); pair.second.self_test(); }
		trackeddescriptorset::self_test();
	}
};

struct trackedqueue : trackable
{
	using trackable::trackable; // inherit constructor
	struct replay_frame_boundary
	{
		uint32_t image_index = CONTAINER_NULL_VALUE;
		bool advance_frame = false;
	};

	VkDevice device = VK_NULL_HANDLE;
	uint32_t device_index = UINT32_MAX;
	VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
	uint32_t queueIndex = UINT32_MAX;
	uint32_t queueFamily = UINT32_MAX;
	uint32_t realIndex = UINT32_MAX;
	uint32_t realFamily = UINT32_MAX;
	VkQueue realQueue = VK_NULL_HANDLE;
	VkQueueFlags queueFlags = VK_QUEUE_FLAG_BITS_MAX_ENUM;

	/// capture only: Trust host to notify us about memory updates? (Propagated from VkDevice)
	bool explicit_host_updates = false;
	bool internally_synchronized_queues = false;
	std::vector<replay_frame_boundary> replay_frame_boundaries;
	std::vector<uint32_t> replay_unfenced_pending_commandbuffers;

	void self_test() const
	{
		static_assert(offsetof(trackedqueue, magic) == 0, "ICD loader magic must be at offset zero!");
		assert(device != VK_NULL_HANDLE);
		assert(device_index != UINT32_MAX);
		assert(physicalDevice != VK_NULL_HANDLE);
		assert(queueFlags != VK_QUEUE_FLAG_BITS_MAX_ENUM);
		assert(realQueue != VK_NULL_HANDLE);
		assert(queueFlags != VK_QUEUE_FLAG_BITS_MAX_ENUM);
		assert(queueIndex != UINT32_MAX);
		assert(realIndex != UINT32_MAX);
		assert(queueFamily != UINT32_MAX);
		assert(realFamily != UINT32_MAX);
		trackable::self_test();
	}
};

struct trackedindirectexecutionset : trackable
{
	using trackable::trackable; // inherit constructor
	VkIndirectExecutionSetInfoTypeEXT type = VK_INDIRECT_EXECUTION_SET_INFO_TYPE_MAX_ENUM_EXT;

	void self_test() const
	{
		assert(type != VK_INDIRECT_EXECUTION_SET_INFO_TYPE_MAX_ENUM_EXT);
		trackable::self_test();
	}
};

struct trackedindirectcommandslayout : trackable
{
	using trackable::trackable; // inherit constructor
	VkIndirectCommandsLayoutUsageFlagsEXT flags = VK_INDIRECT_COMMANDS_LAYOUT_USAGE_FLAG_BITS_MAX_ENUM_EXT;
	VkShaderStageFlags stages = VK_SHADER_STAGE_FLAG_BITS_MAX_ENUM;
	uint32_t indirectStride = UINT32_MAX;
	uint32_t pipeline_layout_index = CONTAINER_INVALID_INDEX; // is optional
	// TBD we need to store the indirect command tokens here, at least for postprocessing needs, but this is not trivial

	void self_test() const
	{
		assert(flags != VK_INDIRECT_COMMANDS_LAYOUT_USAGE_FLAG_BITS_MAX_ENUM_EXT);
		assert(stages != VK_SHADER_STAGE_FLAG_BITS_MAX_ENUM);
		assert(indirectStride != UINT32_MAX);
		trackable::self_test();
	}
};

struct trackedevent_trace : trackable
{
	using trackable::trackable; // inherit constructor
};

struct trackeddescriptorpool_trace : trackable
{
	using trackable::trackable; // inherit constructor
};

struct trackedcommandpool_trace : trackable
{
	using trackable::trackable; // inherit constructor
	std::unordered_set<trackedcmdbuffer_trace*> commandbuffers;
};

struct trackedrenderpass : trackable
{
	using trackable::trackable; // inherit constructor
	std::vector<VkAttachmentDescription> attachments;
};

struct trackedframebuffer : trackable
{
	using trackable::trackable; // inherit constructor
	std::vector<trackedimageview*> imageviews;
	VkFramebufferCreateFlags flags = (VkFramebufferCreateFlags)0;
	uint32_t width = 0;
	uint32_t height = 0;
	uint32_t layers = 0;

	void self_test() const
	{
		static_assert(offsetof(trackedframebuffer, magic) == 0, "ICD loader magic must be at offset zero!");
		for (const auto v : imageviews) v->self_test();
		trackable::self_test();
	}
};

struct trackeddescriptorupdatetemplate : trackable
{
	using trackable::trackable; // inherit constructor
	VkDescriptorUpdateTemplateType type = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_MAX_ENUM;
	VkDescriptorUpdateTemplateCreateFlags flags = 0; // reserved
	uint64_t data_size = 0;
	std::vector<VkDescriptorUpdateTemplateEntry> entries;
};

/// Only called for capture, for replay we read this info off the metadata
inline void trackedmemory::bind(trackedobject* obj)
{
	obj->backing_index = index;
	// only 1-to-1 aliasing for now
	auto it = usage.find(obj->offset);
	if (it != usage.end()) // we are aliasing some other object
	{
		trackedobject* other = it->second;
		if (obj->object_type == VK_OBJECT_TYPE_IMAGE && other->object_type == VK_OBJECT_TYPE_IMAGE)
		{
			trackedimage* imgobj = (trackedimage*)obj;
			trackedimage* imgother = (trackedimage*)it->second;
			ILOG("We found aliasing images %u (size %u, imagetype %s, format %s) and %u (size %u, imagetype %s, format %s) at offset %lu", obj->index,
			     (unsigned)obj->size, VkImageType_to_string(imgobj->imageType).c_str(), VkFormat_to_string(imgobj->format).c_str(), other->index, (unsigned)other->size,
			     VkImageType_to_string(imgother->imageType).c_str(), VkFormat_to_string(imgother->format).c_str(), (unsigned long)obj->offset);
		}
		else ILOG("We found aliasing objects %s %u (size %u) and %s %u (size %u) at offset %lu", pretty_print_VkObjectType(obj->object_type), obj->index,
		     (unsigned)obj->size, pretty_print_VkObjectType(other->object_type), other->index, (unsigned)other->size, (unsigned long)obj->offset);
		assert(obj->offset == it->first); // offset must be the same for now, TBD improve to find more cases
		other->alias_type = obj->object_type;
		other->alias_index = obj->index;
		obj->alias_type = other->object_type;
		obj->alias_index = other->index;
	}
	usage.insert({obj->offset, obj});
}

inline void trackedmemory::unbind(trackedobject* obj)
{
	auto it = usage.find(obj->offset);
	assert(it != usage.end());
	for (; it != usage.end(); ++it)
	{
		if (it->first == obj->offset)
		{
			usage.erase(it);
			return;
		}
	}
}

inline const char* get_packet_name(packet_type type, uint16_t call_id)
{
	switch (type)
	{
	case PACKET_VULKAN_API_CALL: assert(call_id != UINT16_MAX); return vulkan_get_function_name(call_id);
	case PACKET_OPENCL_API_CALL: assert(call_id != UINT16_MAX); return opencl_get_function_name(call_id);
	case PACKET_LITERT_LM_API_CALL: assert(call_id != UINT16_MAX); return litert_lm_get_function_name(call_id);
	case PACKET_THREAD_BARRIER: return "thread_barrier";
	case PACKET_IMAGE_UPDATE: return "legacy_image_update";
	case PACKET_BUFFER_UPDATE: return "legacy_buffer_update";
	case PACKET_VULKANSC_API_CALL: assert(false); return "TBD";
	case PACKET_TENSOR_UPDATE: return "tensor_update";
	case PACKET_IMAGE_UPDATE2: return "image_update";
	case PACKET_BUFFER_UPDATE2: return "buffer_update";
	case PACKET_IMAGE_INITIALIZATION: return "image_initialization";
	case PACKET_BUFFER_INITIALIZATION: return "buffer_initialization";
	case PACKET_JUMP: return "jump_point";
	}
	assert(false);
	return "error";
}

inline std::string describe_change_source(const change_source& src)
{
	assert(src.packet_type != UINT8_MAX);
	const char* name = get_packet_name((packet_type)src.packet_type, src.call_id);
	return "Memory last written to by " + std::string(name) + " at frame " + std::to_string(src.frame) + " packet number " + std::to_string(src.packet) + " thread " + std::to_string(src.thread);
}
