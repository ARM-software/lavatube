#define SPV_ENABLE_UTILITY_CODE 1
#include <spirv/unified1/spirv.h>
#include <algorithm>
#include <deque>
#include <unordered_set>
#include <unordered_map>
#include <cstring>
#include <cstdlib>
#include <cstddef>
#include <cstdio>
#include "spirv-simulator/framework/spirv_simulator.hpp"

#include "execute_commands.h"

#include "read_auto.h"
#include "markings.h"
#include "suballocator.h"

#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-function"

struct simulator_buffer_range
{
	const void* base_ptr = nullptr;
	size_t size = 0;
	trackedbuffer* buffer_data = nullptr;
	VkDeviceSize buffer_offset = 0;
	const host_write_regions* source_regions = nullptr;
	uint32_t set = UINT32_MAX;
	uint32_t binding = UINT32_MAX;
	bool physical_address_backing = false;
	VkObjectType source_object_type = VK_OBJECT_TYPE_UNKNOWN;
	uint32_t source_object_index = CONTAINER_NULL_VALUE;
	uint32_t source_stage_index = CONTAINER_NULL_VALUE;
};

struct discovered_buffer_marking
{
	trackedbuffer* buffer_data = nullptr;
	VkObjectType output_object_type = VK_OBJECT_TYPE_UNKNOWN;
	uint32_t output_object_index = CONTAINER_NULL_VALUE;
	uint32_t output_stage_index = CONTAINER_NULL_VALUE;
	VkDeviceSize offset = 0;
	VkDeviceSize size = 0;
	VkMarkingTypeARM type = (VkMarkingTypeARM)0;
	VkMarkingSubTypeARM subtype{};
	bool has_explicit_source = false;
	change_source source;
};

static void merge_discovered_markings(command_execution_data& data, const std::vector<discovered_buffer_marking>& discovered);

static SPIRVSimulator::InternalPersistentData simulator_persistent_data;

static uint64_t simulator_pointer_bits(const void* ptr)
{
	return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ptr));
}

static size_t count_simulator_output_candidates(const SPIRVSimulator::SimulationResults& results)
{
	size_t count = 0;
	for (const auto& candidates : results.output_candidates)
	{
		count += candidates.second.size();
	}
	return count;
}

static const char* simulator_owner_name(VkPipelineBindPoint bind_point, bool shader_object)
{
	if (shader_object) return "shader_object";
	switch (bind_point)
	{
	case VK_PIPELINE_BIND_POINT_COMPUTE: return "compute_pipeline";
	case VK_PIPELINE_BIND_POINT_GRAPHICS: return "graphics_pipeline";
	case VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR: return "raytracing_pipeline";
	case VK_PIPELINE_BIND_POINT_DATA_GRAPH_ARM: return "data_graph_pipeline";
	default: return "unknown_pipeline";
	}
}

static std::string summarize_simulator_descriptor_ranges(const std::vector<simulator_buffer_range>& ranges,
	uint32_t& descriptor_count, uint32_t& physical_address_count, uint32_t& other_count)
{
	descriptor_count = 0;
	physical_address_count = 0;
	other_count = 0;
	std::string summary;
	uint32_t printed = 0;
	for (const simulator_buffer_range& range : ranges)
	{
		if (range.physical_address_backing)
		{
			physical_address_count++;
			continue;
		}
		if (range.set == UINT32_MAX || range.binding == UINT32_MAX)
		{
			other_count++;
			continue;
		}
		descriptor_count++;
		if (printed >= 8) continue;
		char text[160];
		snprintf(text, sizeof(text), "%sset=%u.binding=%u.%s[%u]+%llu:%llu",
			printed == 0 ? "" : ",",
			(unsigned)range.set, (unsigned)range.binding,
			range.buffer_data ? pretty_print_VkObjectType(range.buffer_data->object_type) : "source",
			range.buffer_data ? range.buffer_data->index : CONTAINER_NULL_VALUE,
			(unsigned long long)range.buffer_offset,
			(unsigned long long)range.size);
		summary += text;
		printed++;
	}
	if (descriptor_count > printed)
	{
		char text[64];
		snprintf(text, sizeof(text), ",...+%u", (unsigned)(descriptor_count - printed));
		summary += text;
	}
	if (summary.empty()) summary = "none";
	return summary;
}

static void register_simulator_buffer_range(std::vector<simulator_buffer_range>& ranges, const void* base_ptr, size_t size,
	trackedbuffer* buffer_data, VkDeviceSize buffer_offset, uint32_t set = UINT32_MAX, uint32_t binding = UINT32_MAX, bool physical_address_backing = false,
	const host_write_regions* source_regions = nullptr, VkObjectType source_object_type = VK_OBJECT_TYPE_UNKNOWN, uint32_t source_object_index = CONTAINER_NULL_VALUE,
	uint32_t source_stage_index = CONTAINER_NULL_VALUE)
{
	if (!base_ptr || (!buffer_data && !source_regions) || size == 0) return;
	for (const simulator_buffer_range& existing : ranges)
	{
		if (existing.base_ptr == base_ptr && existing.size == size && existing.buffer_data == buffer_data
			&& existing.buffer_offset == buffer_offset && existing.source_regions == source_regions && existing.physical_address_backing == physical_address_backing
			&& existing.source_object_type == source_object_type && existing.source_object_index == source_object_index && existing.source_stage_index == source_stage_index)
		{
			return;
		}
	}
	ranges.push_back({
		.base_ptr = base_ptr,
		.size = size,
		.buffer_data = buffer_data,
		.buffer_offset = buffer_offset,
		.source_regions = source_regions,
		.set = set,
		.binding = binding,
		.physical_address_backing = physical_address_backing,
		.source_object_type = source_object_type,
		.source_object_index = source_object_index,
		.source_stage_index = source_stage_index,
	});
}

static const simulator_buffer_range* find_simulator_range(const std::vector<simulator_buffer_range>& ranges, const void* source_ptr,
	VkDeviceSize byte_offset, VkDeviceSize size, VkDeviceSize& out_offset)
{
	if (!source_ptr || size == 0) return nullptr;
	const std::byte* source = static_cast<const std::byte*>(source_ptr);
	for (const simulator_buffer_range& range : ranges)
	{
		const std::byte* base = static_cast<const std::byte*>(range.base_ptr);
		const std::byte* end = base + range.size;
		if (source < base || source > end) continue;
		const VkDeviceSize local = (VkDeviceSize)(source - base) + byte_offset;
		if (local + size > range.size) continue;
		out_offset = local;
		return &range;
	}
	return nullptr;
}

static const simulator_buffer_range* find_simulator_storage_class_range(const std::vector<simulator_buffer_range>& ranges,
	const SPIRVSimulator::DataSourceBits& source, VkDeviceSize size, VkDeviceSize& out_offset)
{
	if (size == 0) return nullptr;
	if (source.storage_class == spv::StorageClassPushConstant)
	{
		for (const simulator_buffer_range& range : ranges)
		{
			if (!range.source_regions) continue;
			if (source.byte_offset > range.size || size > range.size - source.byte_offset) continue;
			out_offset = source.byte_offset;
			return &range;
		}
	}
	else if (source.storage_class == spv::StorageClassUniform
		|| source.storage_class == spv::StorageClassStorageBuffer
		|| source.storage_class == spv::StorageClassUniformConstant)
	{
		for (const simulator_buffer_range& range : ranges)
		{
			if (!range.buffer_data) continue;
			if (range.set != source.set_id || range.binding != source.binding_id) continue;
			if (source.byte_offset > range.size || size > range.size - source.byte_offset) continue;
			out_offset = source.byte_offset;
			return &range;
		}
	}
	return nullptr;
}

static const simulator_buffer_range* find_simulator_source_range(const std::vector<simulator_buffer_range>& ranges,
	const SPIRVSimulator::DataSourceBits& source, VkDeviceSize size, VkDeviceSize& out_offset)
{
	if (source.location == SPIRVSimulator::SpecConstant)
	{
		return find_simulator_range(ranges, source.source_ptr, source.byte_offset, size, out_offset);
	}
	if (source.location == SPIRVSimulator::StorageClass)
	{
		const simulator_buffer_range* range = find_simulator_range(ranges, source.source_ptr, source.byte_offset, size, out_offset);
		if (!range) range = find_simulator_storage_class_range(ranges, source, size, out_offset);
		return range;
	}
	return nullptr;
}

static bool get_range_source_reference(const simulator_buffer_range& range, VkDeviceSize local_offset, VkDeviceSize size, host_write_reference& out)
{
	if (range.source_regions)
	{
		return range.source_regions->try_get_reference(range.buffer_offset + local_offset, size, out);
	}
	if (range.buffer_data)
	{
		return range.buffer_data->source.try_get_reference(range.buffer_offset + local_offset, size, out);
	}
	return false;
}

static VkObjectType range_output_object_type(const simulator_buffer_range& range, const host_write_reference& source_ref)
{
	return range.source_object_type == VK_OBJECT_TYPE_UNKNOWN ? source_ref.object_type : range.source_object_type;
}

static uint32_t range_output_object_index(const simulator_buffer_range& range, const host_write_reference& source_ref)
{
	return range.source_object_type == VK_OBJECT_TYPE_UNKNOWN ? source_ref.object_index : range.source_object_index;
}

static uint32_t range_output_stage_index(const simulator_buffer_range& range, const host_write_reference& source_ref)
{
	return range.source_stage_index == CONTAINER_NULL_VALUE ? source_ref.stage_index : range.source_stage_index;
}

static VkDeviceSize range_output_offset(const simulator_buffer_range& range, const host_write_reference& source_ref,
	VkDeviceSize local_offset)
{
	if (source_ref.object_type != VK_OBJECT_TYPE_UNKNOWN && source_ref.object_index != CONTAINER_NULL_VALUE)
	{
		assert(source_ref.object_offset >= 0);
		return (VkDeviceSize)source_ref.object_offset;
	}
	return range.buffer_offset + local_offset;
}

static void abort_missing_range_source(const simulator_buffer_range& range, VkDeviceSize local_offset, VkDeviceSize size, const char* context)
{
	if (range.buffer_data)
	{
		ABORT("%s needs host-write provenance for %s[%u] offset=%llu size=%llu, but coverage is missing or spans multiple sources",
			context, pretty_print_VkObjectType(range.buffer_data->object_type), range.buffer_data->index,
			(unsigned long long)(range.buffer_offset + local_offset), (unsigned long long)size);
	}
	ABORT("%s needs host-write provenance for simulator range offset=%llu size=%llu, but coverage is missing or spans multiple sources",
		context, (unsigned long long)(range.buffer_offset + local_offset), (unsigned long long)size);
}

static bool collect_contiguous_device_address_marking(const std::vector<simulator_buffer_range>& ranges,
	const SPIRVSimulator::PhysicalAddressData& pointer_data, std::vector<discovered_buffer_marking>& discovered)
{
	struct source_component
	{
		const simulator_buffer_range* range = nullptr;
		VkDeviceSize local_offset = 0;
		uint64_t bitcount = 0;
		uint64_t val_bit_offset = 0;
	};

	std::vector<source_component> components;
	for (const SPIRVSimulator::DataSourceBits& source : pointer_data.bit_components)
	{
		if (source.location != SPIRVSimulator::StorageClass && source.location != SPIRVSimulator::SpecConstant) continue;
		if (source.bit_offset != 0 || source.bitcount == 0 || source.bitcount % 8 != 0 || source.val_bit_offset % 8 != 0) continue;
		if (source.val_bit_offset >= sizeof(VkDeviceAddress) * 8) continue;
		if (source.val_bit_offset + source.bitcount > sizeof(VkDeviceAddress) * 8) continue;
		VkDeviceSize local_offset = 0;
		const simulator_buffer_range* range = find_simulator_source_range(ranges, source, source.bitcount / 8, local_offset);
		if (!range) continue;
		components.push_back({
			.range = range,
			.local_offset = local_offset,
			.bitcount = source.bitcount,
			.val_bit_offset = source.val_bit_offset,
		});
	}
	if (components.empty()) return false;
	std::sort(components.begin(), components.end(), [](const source_component& a, const source_component& b)
	{
		return a.val_bit_offset < b.val_bit_offset;
	});

	const simulator_buffer_range* range = components.front().range;
	const VkDeviceSize base_offset = components.front().local_offset;
	uint64_t covered_bits = 0;
	for (const source_component& component : components)
	{
		if (component.range != range) return false;
		if (component.val_bit_offset != covered_bits) return false;
		const VkDeviceSize expected_offset = base_offset + component.val_bit_offset / 8;
		if (component.local_offset != expected_offset) return false;
		covered_bits += component.bitcount;
	}
	if (covered_bits != sizeof(VkDeviceAddress) * 8) return false;

	host_write_reference source_ref;
	if (!get_range_source_reference(*range, base_offset, sizeof(VkDeviceAddress), source_ref))
	{
		abort_missing_range_source(*range, base_offset, sizeof(VkDeviceAddress), "SPIR-V physical-address source marking");
	}
	const VkObjectType output_object_type = range_output_object_type(*range, source_ref);
	const uint32_t output_object_index = range_output_object_index(*range, source_ref);
	const uint32_t output_stage_index = range_output_stage_index(*range, source_ref);
	const VkDeviceSize output_offset = range_output_offset(*range, source_ref, base_offset);
	VkMarkingSubTypeARM subtype{};
	subtype.deviceAddressType = VK_DEVICE_ADDRESS_TYPE_BUFFER_ARM;
	discovered.push_back({
		.buffer_data = range->buffer_data,
		.output_object_type = output_object_type,
		.output_object_index = output_object_index,
		.output_stage_index = output_stage_index,
		.offset = output_offset,
		.size = sizeof(VkDeviceAddress),
		.type = VK_MARKING_TYPE_DEVICE_ADDRESS_ARM,
		.subtype = subtype,
		.has_explicit_source = true,
		.source = source_ref.source,
	});
	return true;
}

/// TODO This function is temporary until the simulator explores dynamically indexed address arrays and accurately
/// pinpoints addresses inside composite structures.
static bool collect_composite_device_address_marking(const std::vector<simulator_buffer_range>& ranges,
	const SPIRVSimulator::PhysicalAddressData& pointer_data, std::vector<discovered_buffer_marking>& discovered)
{
	bool found = false;
	for (const SPIRVSimulator::DataSourceBits& source : pointer_data.bit_components)
	{
		if (source.location != SPIRVSimulator::StorageClass && source.location != SPIRVSimulator::SpecConstant) continue;
		if (source.bit_offset != 0 || source.bitcount < sizeof(VkDeviceAddress) * 8 || source.bitcount % 8 != 0) continue;
		const VkDeviceSize source_size = source.bitcount / 8;
		VkDeviceSize local_offset = 0;
		const simulator_buffer_range* range = find_simulator_source_range(ranges, source, source_size, local_offset);
		if (!range) continue;
		const std::byte* source_bytes = static_cast<const std::byte*>(range->base_ptr);
		bool address_alignment[sizeof(VkDeviceAddress)] = {};
		for (VkDeviceSize byte_offset = local_offset; byte_offset + sizeof(VkDeviceAddress) <= local_offset + source_size; byte_offset++)
		{
			VkDeviceAddress candidate = 0;
			memcpy(&candidate, source_bytes + byte_offset, sizeof(candidate));
			if (candidate == pointer_data.raw_pointer_value) address_alignment[byte_offset % sizeof(VkDeviceAddress)] = true;
		}
		for (VkDeviceSize byte_offset = 0; byte_offset + sizeof(VkDeviceAddress) <= range->size; byte_offset++)
		{
			if (!address_alignment[byte_offset % sizeof(VkDeviceAddress)]) continue;
			VkDeviceAddress candidate = 0;
			memcpy(&candidate, source_bytes + byte_offset, sizeof(candidate));
			bool known_address = false;
			for (const simulator_buffer_range& candidate_range : ranges)
			{
				if (!candidate_range.physical_address_backing || !candidate_range.buffer_data) continue;
				const VkDeviceAddress base_address = candidate_range.buffer_data->capture_device_address
					? candidate_range.buffer_data->capture_device_address : candidate_range.buffer_data->device_address;
				if (base_address != 0 && candidate >= base_address && candidate - base_address < candidate_range.buffer_data->size)
				{
					known_address = true;
					break;
				}
			}
			if (!known_address) continue;
			host_write_reference source_ref;
			const VkDeviceSize address_offset = byte_offset;
			if (!get_range_source_reference(*range, address_offset, sizeof(VkDeviceAddress), source_ref))
			{
				abort_missing_range_source(*range, address_offset, sizeof(VkDeviceAddress), "SPIR-V composite physical-address source marking");
			}
			VkMarkingSubTypeARM subtype{};
			subtype.deviceAddressType = VK_DEVICE_ADDRESS_TYPE_BUFFER_ARM;
			discovered.push_back({
				.buffer_data = range->buffer_data,
				.output_object_type = range_output_object_type(*range, source_ref),
				.output_object_index = range_output_object_index(*range, source_ref),
				.output_stage_index = range_output_stage_index(*range, source_ref),
				.offset = range_output_offset(*range, source_ref, address_offset),
				.size = sizeof(VkDeviceAddress),
				.type = VK_MARKING_TYPE_DEVICE_ADDRESS_ARM,
				.subtype = subtype,
				.has_explicit_source = true,
				.source = source_ref.source,
			});
			found = true;
		}
	}
	return found;
}

static void merge_simulator_output_candidates(const shader_stage& stage, const change_source& source,
	const std::unordered_map<const void*, simulator_buffer_range>& range_lookup, const SPIRVSimulator::SimulationResults& results)
{
	for (const auto& candidates : results.output_candidates)
	{
		DLOG("Found set of %u candidates for %p", (unsigned)candidates.second.size(), candidates.first);
		const auto range_it = range_lookup.find(candidates.first);
		for (const auto& candidate : candidates.second)
		{
			if (range_it != range_lookup.end())
			{
				const simulator_buffer_range& range = range_it->second;
				if (range.set != UINT32_MAX && range.binding != UINT32_MAX)
				{
					DLOG("SPIRV candidate %s in %s set=%u binding=%u base=%p offset=%lu address=0x%llx", candidate.verified ? "verified" : "UNVERIFIED", stage.name.c_str(),
						(unsigned)range.set, (unsigned)range.binding, candidates.first, (unsigned long)candidate.offset,
						(unsigned long long)candidate.address);
				}
				else if (range.physical_address_backing)
				{
					DLOG("SPIRV candidate %s in %s physical-address buffer=%u base=%p offset=%lu address=0x%llx", candidate.verified ? "verified" : "UNVERIFIED",
						stage.name.c_str(), (unsigned)range.buffer_data->index, candidates.first, (unsigned long)candidate.offset,
						(unsigned long long)candidate.address);
				}
				else
				{
					DLOG("SPIRV candidate %s in %s buffer=%u base=%p offset=%lu address=0x%llx", candidate.verified ? "verified" : "UNVERIFIED", stage.name.c_str(),
						(unsigned)range.buffer_data->index, candidates.first, (unsigned long)candidate.offset,
						(unsigned long long)candidate.address);
				}
				if (candidate.verified)
				{
					range.buffer_data->source.register_source(range.buffer_offset + candidate.offset, sizeof(uint64_t), source,
						1, 0, range.buffer_data->object_type, range.buffer_data->index);
				}
			}
			else
			{
				DLOG("SPIRV candidate %s in %s base=%p offset=%lu address=0x%llx", candidate.verified ? "verified" : "UNVERIFIED", stage.name.c_str(), candidates.first,
					(unsigned long)candidate.offset, (unsigned long long)candidate.address);
			}
		}
	}
}

static void copy_simulator_source_span(const simulator_buffer_range& dst_range, const simulator_buffer_range& src_range,
	VkDeviceSize dst_offset, VkDeviceSize src_offset, VkDeviceSize size)
{
	if (!dst_range.buffer_data || size == 0) return;
	const host_write_regions* src_sources = src_range.source_regions;
	if (!src_sources && src_range.buffer_data) src_sources = &src_range.buffer_data->source;
	if (!src_sources) return;
	dst_range.buffer_data->source.copy_sources(*src_sources, dst_range.buffer_offset + dst_offset, src_range.buffer_offset + src_offset, size);
}

static void merge_simulator_source_copies(const std::vector<simulator_buffer_range>& ranges,
	const SPIRVSimulator::MemoryFlagTracker& memory_flag_tracker)
{
	for (const simulator_buffer_range& dst_range : ranges)
	{
		if (!dst_range.buffer_data) continue;
		const uint64_t dst_base = simulator_pointer_bits(dst_range.base_ptr);
		const auto spans = memory_flag_tracker.queryRangeDetailed(dst_base, dst_range.size);
		for (const auto& span : spans)
		{
			if (span.origin != SPIRVSimulator::MemoryFlagTracker::MappingOrigin::Copy) continue;
			const uint64_t dst_start = std::max<uint64_t>(span.start, dst_base);
			const uint64_t dst_end = std::min<uint64_t>(span.end, dst_base + dst_range.size);
			if (dst_start >= dst_end) continue;

			uint64_t copied = 0;
			while (copied < dst_end - dst_start)
			{
				const uint64_t src_address = span.root_address + (dst_start - span.start) + copied;
				const VkDeviceSize remaining = (VkDeviceSize)(dst_end - dst_start - copied);
				VkDeviceSize src_offset = 0;
				const simulator_buffer_range* src_range = find_simulator_range(ranges,
					reinterpret_cast<const void*>(static_cast<uintptr_t>(src_address)), 0, 1, src_offset);
				if (!src_range) break;
				const VkDeviceSize copy_size = std::min<VkDeviceSize>(remaining, src_range->size - src_offset);
				copy_simulator_source_span(dst_range, *src_range, (VkDeviceSize)(dst_start - dst_base + copied), src_offset, copy_size);
				copied += copy_size;
			}
		}
	}
}

static void merge_simulator_memory_metadata(const change_source& source, const std::vector<simulator_buffer_range>& ranges,
	const SPIRVSimulator::MemoryFlagTracker& memory_flag_tracker)
{
	for (const simulator_buffer_range& range : ranges)
	{
		if (!range.buffer_data) continue;
		const uint64_t base = simulator_pointer_bits(range.base_ptr);
		const auto spans = memory_flag_tracker.queryRangeDetailed(base, range.size);
		for (const auto& span : spans)
		{
			if ((span.flags & SPS_FLAG_IS_PBUFFER_PTR) == 0) continue;
			const uint64_t start = std::max<uint64_t>(span.start, base);
			const uint64_t end = std::min<uint64_t>(span.end, base + range.size);
			if (start >= end) continue;
			const VkDeviceSize range_offset = range.buffer_offset + (start - base);
			host_write_reference reference;
			if (range.buffer_data->source.try_get_reference(range_offset, end - start, reference))
			{
				range.buffer_data->source.register_source(range_offset, end - start, reference.source,
					1, 0, reference.object_type, reference.object_index, reference.stage_index, reference.object_offset);
			}
			else
			{
				range.buffer_data->source.register_source(range_offset, end - start, source,
					1, 0, range.buffer_data->object_type, range.buffer_data->index);
			}
		}
	}
}

// Compressed results describe source slots, including padding and descending
// traversal. They intentionally have no scalar bit_components.
static void collect_compressed_device_address_markings(const std::vector<simulator_buffer_range>& ranges,
	const SPIRVSimulator::PhysicalAddressData& pointer_data, const SPIRVSimulator::MemoryFlagTracker& tracker,
	std::vector<discovered_buffer_marking>& discovered)
{
	if (!pointer_data.HasValidPhysicalAddressRange()) ABORT("SPIR-V simulator returned an invalid compressed pointer result");
	const auto& source = *pointer_data.physical_address_range->elementwise_source;
	const auto& slots = source.slots;
	if (slots.count == 0 || slots.element_size != sizeof(VkDeviceAddress)
		|| source.kind == SPIRVSimulator::ElementwiseSourceStorageKind::Unavailable)
	{
		ABORT("SPIR-V simulator returned an unusable compressed pointer source");
	}
	uint64_t packed_size = 0;
	if (source.kind == SPIRVSimulator::ElementwiseSourceStorageKind::PackedSnapshot
		&& (!SPIRVSimulator::CheckedMulU64(slots.count, slots.element_size, packed_size)
			|| packed_size != source.packed_snapshot.size()))
	{
		ABORT("SPIR-V simulator returned an incomplete pointer snapshot");
	}
	for (uint64_t i = 0; i < slots.count; ++i)
	{
		int64_t delta = 0;
		uint64_t address = 0;
		if (!SPIRVSimulator::CheckedMulI64ByU64(slots.byte_stride, i, delta)
			|| !(delta >= 0 ? SPIRVSimulator::CheckedAddU64(slots.first_address, uint64_t(delta), address)
				: SPIRVSimulator::CheckedSubU64(slots.first_address, SPIRVSimulator::MagnitudeI64(delta), address)))
		{
			ABORT("SPIR-V simulator compressed pointer slot address overflow");
		}
		if (source.kind == SPIRVSimulator::ElementwiseSourceStorageKind::PackedSnapshot)
		{
			const uint64_t snapshot_address = simulator_pointer_bits(source.packed_snapshot.data() + i * slots.element_size);
			const auto spans = tracker.queryRangeDetailed(snapshot_address, slots.element_size);
			uint64_t covered = 0;
			for (const auto& span : spans)
			{
				if (covered == 0) address = span.root_address;
				if (span.start != snapshot_address + covered || span.root_address != address + covered)
				{
					ABORT("SPIR-V compressed pointer snapshot has noncontiguous load-time provenance");
				}
				covered += span.end - span.start;
			}
			if (covered != slots.element_size)
			{
				ABORT("SPIR-V compressed pointer snapshot has incomplete load-time provenance");
			}
		}
		VkDeviceSize local_offset = 0;
		const simulator_buffer_range* range = find_simulator_range(ranges,
			reinterpret_cast<const void*>(static_cast<uintptr_t>(address)), 0, sizeof(VkDeviceAddress), local_offset);
		if (!range) ABORT("SPIR-V compressed pointer source is outside registered simulator ranges");
		host_write_reference source_ref;
		if (!get_range_source_reference(*range, local_offset, sizeof(VkDeviceAddress), source_ref))
		{
			abort_missing_range_source(*range, local_offset, sizeof(VkDeviceAddress), "SPIR-V compressed physical-address source marking");
		}
		VkMarkingSubTypeARM subtype{};
		subtype.deviceAddressType = VK_DEVICE_ADDRESS_TYPE_BUFFER_ARM;
		discovered.push_back({
			.buffer_data = range->buffer_data,
			.output_object_type = range_output_object_type(*range, source_ref),
			.output_object_index = range_output_object_index(*range, source_ref),
			.output_stage_index = range_output_stage_index(*range, source_ref),
			.offset = range_output_offset(*range, source_ref, local_offset),
			.size = sizeof(VkDeviceAddress),
			.type = VK_MARKING_TYPE_DEVICE_ADDRESS_ARM,
			.subtype = subtype,
			.has_explicit_source = true,
			.source = source_ref.source,
		});
	}
}

static void collect_simulator_physical_address_markings(const std::vector<simulator_buffer_range>& ranges,
	const SPIRVSimulator::SimulationResults& results, const SPIRVSimulator::MemoryFlagTracker& tracker,
	std::vector<discovered_buffer_marking>& discovered)
{
	VkMarkingSubTypeARM subtype{};
	subtype.deviceAddressType = VK_DEVICE_ADDRESS_TYPE_BUFFER_ARM;
	for (const SPIRVSimulator::PhysicalAddressData& pointer_data : results.physical_address_data)
	{
		if (pointer_data.physical_address_range.has_value())
		{
			collect_compressed_device_address_markings(ranges, pointer_data, tracker, discovered);
			continue;
		}
		bool found_source = false;
		for (const SPIRVSimulator::DataSourceBits& source : pointer_data.bit_components)
		{
			if (source.location != SPIRVSimulator::StorageClass && source.location != SPIRVSimulator::SpecConstant) continue;
			if (source.bit_offset != 0 || source.val_bit_offset != 0 || source.bitcount != sizeof(VkDeviceAddress) * 8) continue;
			VkDeviceSize local_offset = 0;
			const simulator_buffer_range* range = find_simulator_source_range(ranges, source, sizeof(VkDeviceAddress), local_offset);
			if (!range) continue;
			host_write_reference source_ref;
			if (!get_range_source_reference(*range, local_offset, sizeof(VkDeviceAddress), source_ref))
			{
				abort_missing_range_source(*range, local_offset, sizeof(VkDeviceAddress), "SPIR-V physical-address source marking");
			}
			const VkObjectType output_object_type = range_output_object_type(*range, source_ref);
			const uint32_t output_object_index = range_output_object_index(*range, source_ref);
			const uint32_t output_stage_index = range_output_stage_index(*range, source_ref);
			const VkDeviceSize output_offset = range_output_offset(*range, source_ref, local_offset);
			discovered.push_back({
				.buffer_data = range->buffer_data,
				.output_object_type = output_object_type,
				.output_object_index = output_object_index,
				.output_stage_index = output_stage_index,
				.offset = output_offset,
				.size = sizeof(VkDeviceAddress),
				.type = VK_MARKING_TYPE_DEVICE_ADDRESS_ARM,
				.subtype = subtype,
				.has_explicit_source = true,
				.source = source_ref.source,
			});
			found_source = true;
		}
		if (!found_source) found_source = collect_contiguous_device_address_marking(ranges, pointer_data, discovered);
		if (collect_composite_device_address_marking(ranges, pointer_data, discovered)) found_source = true;
	}
}

static bool run_spirv(command_execution_data& data, shader_stage& stage, const change_source& source,
	VkPipelineBindPoint owner_bind_point, uint32_t owner_index, bool shader_object, const trackedcommand::compute_dispatch* dispatch = nullptr)
{
	// Avoid rebuilding inputs for shaders the simulator has already proven cannot produce useful metadata.
	// The simulator repeats this check in its constructor to handle another worker marking the shader meanwhile.
	if (simulator_persistent_data.IsUninteresting(stage.unique_index)) return true;

	const uint64_t shader_setup_start = gettime();
	SPIRVSimulator::SimulationData inputs;
	SPIRVSimulator::SimulationResults results;
	std::deque<uint64_t> opaque_storage;
	std::deque<std::vector<uint64_t>> pointer_array_storage;
	std::vector<simulator_buffer_range> simulator_ranges;
	std::unordered_map<const void*, simulator_buffer_range> range_lookup;
	inputs.push_constants = data.push_constants.empty() ? nullptr : data.push_constants.data();
	if (!data.push_constants.empty())
	{
		register_simulator_buffer_range(simulator_ranges, data.push_constants.data(), data.push_constants.size(), nullptr, 0, UINT32_MAX, UINT32_MAX, false, &data.push_constant_sources);
		inputs.rt_array_lengths[simulator_pointer_bits(data.push_constants.data())][0] = data.push_constants.size();
	}
	inputs.entry_point_op_name = stage.name;
	if (dispatch)
	{
		inputs.has_compute_num_workgroups = true;
		inputs.compute_num_workgroups = { dispatch->groups.x, dispatch->groups.y, dispatch->groups.z };
		inputs.base_workgroups = { dispatch->base.x, dispatch->base.y, dispatch->base.z };
	}
	inputs.specialization_constants = stage.specialization_data.empty() ? nullptr : stage.specialization_data.data();
	if (!stage.specialization_data.empty() && stage.specialization_sources_valid)
	{
		register_simulator_buffer_range(simulator_ranges, stage.specialization_data.data(), stage.specialization_data.size(), nullptr, 0,
			UINT32_MAX, UINT32_MAX, false, &stage.specialization_sources, stage.specialization_source_object_type, stage.specialization_source_object_index,
			stage.specialization_source_stage_index);
	}
	for (const auto& v : stage.specialization_constants)
	{
		inputs.specialization_constant_offsets[v.constantID] = v.offset;
	}
	const command_execution_data::simulator_descriptor_sets empty_descriptor_sets;
	const VkPipelineBindPoint descriptor_bind_point = shader_object
		? (stage.stage == VK_SHADER_STAGE_COMPUTE_BIT ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS)
		: owner_bind_point;
	const auto descriptor_sets_it = data.descriptor_sets.find(descriptor_bind_point);
	const auto& descriptor_sets = descriptor_sets_it == data.descriptor_sets.end() ? empty_descriptor_sets : descriptor_sets_it->second;
	for (const auto& set_pair : descriptor_sets)
	{
		auto& set_bindings = inputs.bindings[set_pair.first];
		for (const auto& binding_pair : set_pair.second)
		{
			const command_execution_data::simulator_binding& binding = binding_pair.second;
			VkDescriptorType descriptor_type = binding.descriptor_type;
			if (descriptor_type == VK_DESCRIPTOR_TYPE_MAX_ENUM)
			{
				if (!binding.buffers.empty() && binding.images.empty() && binding.opaques.empty()) descriptor_type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
				else if (binding.buffers.empty() && !binding.images.empty() && binding.opaques.empty()) descriptor_type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
				else if (binding.buffers.empty() && binding.images.empty() && !binding.opaques.empty()) descriptor_type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
			}
			if (binding.descriptor_buffer_backed)
			{
				if (binding.buffers.empty() || !binding.buffers[0].buffer_data) continue;
				const buffer_access& access = binding.buffers[0];
				const uint32_t buffer_index = access.buffer_data->index;
				suballoc_location loc = data.device_data.allocator->find_buffer_memory(buffer_index);
				assert(loc.mapped);
				std::byte* base = (std::byte*)loc.mapped;
				std::byte* binding_ptr = base + access.offset;
				set_bindings[binding_pair.first] = binding_ptr;
				const VkDeviceSize binding_size = (access.size != 0) ? access.size : (access.buffer_data->size - access.offset);
				register_simulator_buffer_range(simulator_ranges, binding_ptr, binding_size, access.buffer_data, access.offset, set_pair.first, binding_pair.first);
				if (binding_size > 0)
				{
					inputs.rt_array_lengths[simulator_pointer_bits(binding_ptr)][0] = static_cast<size_t>(binding_size);
				}
				if ((access.buffer_data->usage2 & VK_BUFFER_USAGE_2_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT) != 0)
				{
					inputs.descriptor_candidates[binding_ptr];
				}
				continue;
			}

			switch (descriptor_type)
			{
			case VK_DESCRIPTOR_TYPE_SAMPLER:
			case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
			case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
			case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
			case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
				{
					void* binding_ptr = nullptr;
					for (auto it = binding.images.rbegin(); it != binding.images.rend(); ++it)
					{
						if (!it->image_data) continue;
						suballoc_location loc = data.device_data.allocator->find_image_memory(it->image_data->index);
						assert(loc.mapped);
						binding_ptr = loc.mapped;
						break;
					}
					if (!binding_ptr && !binding.images.empty())
					{
						static uint64_t dummy_descriptor = 0;
						binding_ptr = &dummy_descriptor;
					}
					if (binding_ptr) set_bindings[binding_pair.first] = binding_ptr;
				}
				break;
			case VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR:
			case VK_DESCRIPTOR_TYPE_TENSOR_ARM:
				for (auto it = binding.opaques.rbegin(); it != binding.opaques.rend(); ++it)
				{
					if (*it == 0) continue;
					opaque_storage.push_back(*it);
					set_bindings[binding_pair.first] = &opaque_storage.back();
					break;
				}
				break;
			case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
			case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
			case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
			case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
			case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
			case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
				{
					if (binding.buffers.empty()) continue;
					if (binding.buffers.size() == 1 && binding.buffers[0].buffer_data)
					{
						const buffer_access& access = binding.buffers[0];
						const uint32_t buffer_index = access.buffer_data->index;
						suballoc_location loc = data.device_data.allocator->find_buffer_memory(buffer_index);
						assert(loc.mapped);
						std::byte* base = (std::byte*)loc.mapped;
						std::byte* binding_ptr = base + access.offset;
						const VkDeviceSize binding_size = (access.size != 0) ? access.size : (access.buffer_data->size - access.offset);
						set_bindings[binding_pair.first] = binding_ptr;
						register_simulator_buffer_range(simulator_ranges, binding_ptr, binding_size, access.buffer_data, access.offset, set_pair.first, binding_pair.first);
						if (binding_size > 0)
						{
							inputs.rt_array_lengths[simulator_pointer_bits(binding_ptr)][0] = static_cast<size_t>(binding_size);
						}
						if ((access.buffer_data->usage2 & VK_BUFFER_USAGE_2_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT) != 0)
						{
							inputs.descriptor_candidates[binding_ptr];
						}
						break;
					}

					pointer_array_storage.emplace_back(binding.buffers.size(), 0);
					std::vector<uint64_t>& pointer_array = pointer_array_storage.back();
					for (size_t i = 0; i < binding.buffers.size(); i++)
					{
						const buffer_access& access = binding.buffers[i];
						if (!access.buffer_data) continue;
						suballoc_location loc = data.device_data.allocator->find_buffer_memory(access.buffer_data->index);
						assert(loc.mapped);
						std::byte* binding_ptr = (std::byte*)loc.mapped + access.offset;
						const VkDeviceSize binding_size = (access.size != 0) ? access.size : (access.buffer_data->size - access.offset);
						pointer_array[i] = simulator_pointer_bits(binding_ptr);
						register_simulator_buffer_range(simulator_ranges, binding_ptr, binding_size, access.buffer_data, access.offset, set_pair.first, binding_pair.first);
						if (binding_size > 0)
						{
							inputs.rt_array_lengths[simulator_pointer_bits(binding_ptr)][0] = static_cast<size_t>(binding_size);
						}
						if ((access.buffer_data->usage2 & VK_BUFFER_USAGE_2_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT) != 0)
						{
							inputs.descriptor_candidates[binding_ptr];
						}
					}
					inputs.rt_array_lengths[simulator_pointer_bits(pointer_array.data())][0] = pointer_array.size();
					set_bindings[binding_pair.first] = pointer_array.data();
				}
				break;
			default:
				break;
			}
		}
	}

	const uint64_t physical_address_setup_start = gettime();
	data.stats.total_descriptor_setup_time += physical_address_setup_start - shader_setup_start;
	if (stage.enables_device_address)
	{
		const size_t buffer_count = VkBuffer_index.size();
		simulator_ranges.reserve(simulator_ranges.size() + buffer_count);
		inputs.physical_address_buffers.reserve(buffer_count);
		inputs.rt_array_lengths.reserve(inputs.rt_array_lengths.size() + buffer_count);
		for (trackedbuffer& buffer_data : VkBuffer_index)
		{
			if (buffer_data.parent_device_index != data.device_data.index) continue;
			if (buffer_data.size == 0) continue;
			const uint64_t visible_address = buffer_data.capture_device_address ? buffer_data.capture_device_address : buffer_data.device_address;
			if (visible_address == 0) continue;
			if (!buffer_data.is_state(trackedobject::states::bound) && data.device_address_remapping.get_by_address(visible_address) != &buffer_data) continue;
			suballoc_location loc = data.device_data.allocator->find_buffer_memory(buffer_data.index);
			if (!loc.mapped) continue;
			std::byte* base = (std::byte*)loc.mapped;
			inputs.physical_address_buffers[visible_address] = std::make_pair(static_cast<size_t>(buffer_data.size), base);
			inputs.rt_array_lengths[simulator_pointer_bits(base)][0] = static_cast<size_t>(buffer_data.size);
			register_simulator_buffer_range(simulator_ranges, base, buffer_data.size, &buffer_data, 0, UINT32_MAX, UINT32_MAX, true);
			if ((buffer_data.usage2 & VK_BUFFER_USAGE_2_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT) != 0)
			{
				inputs.descriptor_candidates[base];
			}
		}
	}

	const uint64_t range_lookup_start = gettime();
	data.stats.total_physical_address_setup_time += range_lookup_start - physical_address_setup_start;
	range_lookup.reserve(simulator_ranges.size());
	for (const simulator_buffer_range& range : simulator_ranges)
	{
		range_lookup.emplace(range.base_ptr, range);
	}

	inputs.shader_id = stage.unique_index;
	SPIRVSimulator::MemoryFlagTracker memory_flag_tracker;
	const uint64_t simulator_init_start = gettime();
	data.stats.total_range_lookup_time += simulator_init_start - range_lookup_start;
	data.stats.total_shader_setup_time += simulator_init_start - shader_setup_start;
	SPIRVSimulator::SPIRVSimulator sim(stage.code, &memory_flag_tracker, &inputs, &results, &simulator_persistent_data, false, ERROR_RAISE_ON_BUFFERS_INCOMPLETE);
	const uint64_t simulator_run_start = gettime();
	sim.Run();
	const uint64_t simulator_run_time_ns = gettime() - simulator_run_start;
	stage.total_run_time_ns += simulator_run_time_ns;
	stage.slowest_run_time_ns = std::max(stage.slowest_run_time_ns, simulator_run_time_ns);
	data.stats.total_spirv_run_time += simulator_run_time_ns;
	data.stats.total_init_time += simulator_run_start - simulator_init_start;
	if (simulator_run_time_ns > data.stats.slowest.run_time_ns)
	{
		data.stats.slowest.run_time_ns = simulator_run_time_ns;
		data.stats.slowest.stage = stage.stage;
		data.stats.slowest.shader_module_index = stage.shader_module_index;
	}
	const uint64_t shader_result_start = gettime();

	if (results.full_dispatch_needed)
	{
		ABORT("SPIRV simulator requires unsupported full dispatch for shader %s (shader_module=%u, stage=%u)",
			stage.name.c_str(), stage.shader_module_index, (unsigned)stage.stage);
	}
	if (results.read_side_pointer_coverage_incomplete)
	{
		ABORT("SPIRV simulator has incomplete read-side pointer coverage for shader %s (shader_module=%u, stage=%u); full dispatch or another coverage fallback is required and unsupported",
			stage.name.c_str(), stage.shader_module_index, (unsigned)stage.stage);
	}
	if (results.aborted_long_loop)
	{
		DLOG("SPIRV simulator aborted long loop while executing shader %s", stage.name.c_str());
	}
	if (!results.physical_address_data.empty())
	{
		DLOG("SPIRV simulator found %u physical-address value chains in shader %s", (unsigned)results.physical_address_data.size(), stage.name.c_str());
	}

	std::vector<discovered_buffer_marking> discovered_markings;
	merge_simulator_source_copies(simulator_ranges, memory_flag_tracker);
	collect_simulator_physical_address_markings(simulator_ranges, results, memory_flag_tracker, discovered_markings);
	if (p__debug_level >= 1)
	{
		uint32_t descriptor_count = 0;
		uint32_t physical_address_count = 0;
		uint32_t other_count = 0;
		const std::string descriptor_summary = summarize_simulator_descriptor_ranges(simulator_ranges,
			descriptor_count, physical_address_count, other_count);
		const std::string source_summary = describe_change_source(source);
		DLOG("SPIRV summary cmd_buffer=%u source=\"%s\" owner=%s[%u] stage_index=%u stage=%s shader_module=%u entry=%s init_time=%.2fms run_time=%.2fms ranges=%u descriptor_ranges=%u physical_address_buffers=%u other_inputs=%u descriptors=%s physical_address_data=%u output_candidate_sets=%u output_candidates=%u discovered_markings=%u full_dispatch_needed=%u aborted_long_loop=%u had_arbitrary_write=%u",
			(unsigned)data.cmdbuffer_data.index,
			source_summary.c_str(),
			simulator_owner_name(owner_bind_point, shader_object),
			(unsigned)owner_index,
			(unsigned)stage.index,
			shader_stage_name(stage.stage),
			(unsigned)stage.shader_module_index,
			stage.name.c_str(),
			ns_to_ms(simulator_run_start - simulator_init_start),
			ns_to_ms(simulator_run_time_ns),
			(unsigned)simulator_ranges.size(),
			(unsigned)descriptor_count,
			(unsigned)physical_address_count,
			(unsigned)other_count,
			descriptor_summary.c_str(),
			(unsigned)results.physical_address_data.size(),
			(unsigned)results.output_candidates.size(),
			(unsigned)count_simulator_output_candidates(results),
			(unsigned)discovered_markings.size(),
			(unsigned)results.full_dispatch_needed,
			(unsigned)results.aborted_long_loop,
			(unsigned)results.had_arbitrary_write);
	}
	merge_discovered_markings(data, discovered_markings);
	merge_simulator_output_candidates(stage, source, range_lookup, results);
	merge_simulator_memory_metadata(source, simulator_ranges, memory_flag_tracker);
	data.stats.total_shader_result_time += gettime() - shader_result_start;

	return true;
}

struct mapped_address_range
{
	std::byte* ptr = nullptr;
	VkDeviceSize size = 0;
	VkDeviceSize buffer_offset = 0;
	trackedbuffer* buffer_data = nullptr;
};

static bool map_device_address_range(const command_execution_data& data, VkDeviceAddress address, VkDeviceSize size, mapped_address_range& out, const char* label)
{
	if (address == 0 || size == 0) return false;
	trackedobject* obj = data.device_address_remapping.get_by_address(address);
	if (!obj || obj->object_type != VK_OBJECT_TYPE_BUFFER)
	{
		DLOG("Simulator %s address 0x%llx is not a buffer", label, (unsigned long long)address);
		return false;
	}
	trackedbuffer* buffer_data = static_cast<trackedbuffer*>(obj);
	const uint64_t translated = data.device_address_remapping.translate_address(address);
	if (translated == 0)
	{
		DLOG("Simulator %s address 0x%llx could not be remapped", label, (unsigned long long)address);
		return false;
	}
	const VkDeviceSize offset = translated - buffer_data->device_address;
	if (offset + size > buffer_data->size)
	{
		DLOG("Simulator %s out of bounds: offset=%llu size=%llu buffer=%llu", label, (unsigned long long)offset,
			(unsigned long long)size, (unsigned long long)buffer_data->size);
		return false;
	}
	suballoc_location loc = data.device_data.allocator->find_buffer_memory(buffer_data->index);
	assert(loc.mapped);
	std::byte* base = (std::byte*)loc.mapped;
	out.ptr = base + offset;
	out.size = size;
	out.buffer_offset = offset;
	out.buffer_data = buffer_data;
	return true;
}

static void add_raytracing_group_stages(const trackedpipeline& pipeline_data, uint32_t group_index, std::unordered_set<uint32_t>& stages)
{
	if (group_index >= pipeline_data.raytracing_groups.size()) return;
	const raytracing_group& group = pipeline_data.raytracing_groups[group_index];
	auto add_stage = [&](uint32_t stage_index)
	{
		if (stage_index == VK_SHADER_UNUSED_KHR) return;
		if (stage_index >= pipeline_data.shader_stages.size()) return;
		stages.insert(stage_index);
	};
	if (group.type == VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR)
	{
		add_stage(group.general_shader);
	}
	else
	{
		add_stage(group.closest_hit_shader);
		add_stage(group.any_hit_shader);
		add_stage(group.intersection_shader);
	}
}

static int find_raytracing_group_index(const trackedpipeline& pipeline_data, const std::byte* handle_ptr)
{
	const uint32_t handle_size = pipeline_data.raytracing_group_handle_size;
	if (handle_size == 0) return -1;
	uint32_t group_count = pipeline_data.raytracing_group_count;
	if (group_count == 0) group_count = (uint32_t)pipeline_data.raytracing_groups.size();
	if (group_count == 0) return -1;
	const size_t handle_capacity = pipeline_data.raytracing_group_handles.size();
	const size_t max_groups = handle_capacity / handle_size;
	if (max_groups == 0) return -1;
	if (group_count > max_groups) group_count = (uint32_t)max_groups;
	const std::byte* base = pipeline_data.raytracing_group_handles.data();
	for (uint32_t i = 0; i < group_count; i++)
	{
		const std::byte* candidate = base + (size_t)i * handle_size;
		if (memcmp(candidate, handle_ptr, handle_size) == 0) return (int)i;
	}
	return -1;
}

struct discovered_output_markings_bucket
{
	change_source source;
	VkObjectType object_type = VK_OBJECT_TYPE_UNKNOWN;
	uint32_t object_index = CONTAINER_NULL_VALUE;
	uint32_t stage_index = CONTAINER_NULL_VALUE;
	std::vector<discovered_buffer_marking> entries;
};

static VkShaderGroupShaderKHR get_shader_group_handle_marking_subtype(const trackedpipeline& pipeline_data, uint32_t group_index)
{
	if (group_index >= pipeline_data.raytracing_groups.size()) return VK_SHADER_GROUP_SHADER_GENERAL_KHR;
	const raytracing_group& group = pipeline_data.raytracing_groups[group_index];
	switch (group.type)
	{
	case VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR:
		return VK_SHADER_GROUP_SHADER_GENERAL_KHR;
	case VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR:
		if (group.closest_hit_shader != VK_SHADER_UNUSED_KHR) return VK_SHADER_GROUP_SHADER_CLOSEST_HIT_KHR;
		if (group.any_hit_shader != VK_SHADER_UNUSED_KHR) return VK_SHADER_GROUP_SHADER_ANY_HIT_KHR;
		break;
	case VK_RAY_TRACING_SHADER_GROUP_TYPE_PROCEDURAL_HIT_GROUP_KHR:
		if (group.intersection_shader != VK_SHADER_UNUSED_KHR) return VK_SHADER_GROUP_SHADER_INTERSECTION_KHR;
		if (group.closest_hit_shader != VK_SHADER_UNUSED_KHR) return VK_SHADER_GROUP_SHADER_CLOSEST_HIT_KHR;
		if (group.any_hit_shader != VK_SHADER_UNUSED_KHR) return VK_SHADER_GROUP_SHADER_ANY_HIT_KHR;
		break;
	default:
		break;
	}
	return VK_SHADER_GROUP_SHADER_GENERAL_KHR;
}

static VkMarkedOffsetsARM* build_marked_offsets(const std::vector<discovered_buffer_marking>& entries)
{
	assert(!entries.empty());
	VkMarkedOffsetsARM* markings = (VkMarkedOffsetsARM*)malloc(sizeof(VkMarkedOffsetsARM));
	if (!markings) ABORT("Failed to allocate discovered VkMarkedOffsetsARM");
	memset(markings, 0, sizeof(*markings));
	markings->sType = VK_STRUCTURE_TYPE_MARKED_OFFSETS_ARM;
	markings->count = entries.size();
	VkMarkingTypeARM* types = (VkMarkingTypeARM*)malloc(sizeof(VkMarkingTypeARM) * markings->count);
	VkMarkingSubTypeARM* subtypes = (VkMarkingSubTypeARM*)malloc(sizeof(VkMarkingSubTypeARM) * markings->count);
	VkDeviceSize* offsets = (VkDeviceSize*)malloc(sizeof(VkDeviceSize) * markings->count);
	if (!types || !subtypes || !offsets) ABORT("Failed to allocate discovered VkMarkedOffsetsARM arrays");
	markings->pMarkingTypes = types;
	markings->pSubTypes = subtypes;
	markings->pOffsets = offsets;

	for (uint32_t i = 0; i < markings->count; i++)
	{
		types[i] = entries[i].type;
		subtypes[i] = entries[i].subtype;
		offsets[i] = entries[i].offset;
	}
	normalize_marked_offsets(markings);
	return markings;
}

static void merge_discovered_markings(command_execution_data& data, const std::vector<discovered_buffer_marking>& discovered)
{
	std::vector<discovered_output_markings_bucket> output_buckets;
	for (const discovered_buffer_marking& marking : discovered)
	{
		assert(marking.size > 0);
		assert(marking.buffer_data || marking.has_explicit_source);
		discovered_buffer_marking resolved = marking;
		if (!resolved.has_explicit_source)
		{
			host_write_reference reference;
			const bool exact_reference = resolved.buffer_data->source.try_get_reference(resolved.offset, resolved.size, reference);
			if (!exact_reference && !resolved.buffer_data->source.try_get_earliest_reference(resolved.offset, resolved.size,
				resolved.buffer_data->object_type, resolved.buffer_data->index, reference))
			{
				DLOG("Skipping discovered marking for %s[%u] offset=%llu because no source update packet covers it",
					pretty_print_VkObjectType(resolved.buffer_data->object_type), resolved.buffer_data->index,
					(unsigned long long)resolved.offset);
				continue;
			}
			// Opaque values such as shader-group handles can contain unchanged
			// bytes. If their marking spans several provenance fragments, retain the
			// first update of this buffer as the common marking source.
			resolved.source = reference.source;
			resolved.output_object_type = reference.object_type;
			resolved.output_object_index = reference.object_index;
			resolved.output_stage_index = reference.stage_index;
			if (exact_reference && reference.object_offset >= 0) resolved.offset = (VkDeviceSize)reference.object_offset;
			resolved.has_explicit_source = true;
		}
		const change_source& source = resolved.source;

		auto output_it = std::find_if(output_buckets.begin(), output_buckets.end(), [&](const discovered_output_markings_bucket& bucket)
		{
			return same_change_source(bucket.source, source)
				&& bucket.object_type == resolved.output_object_type
				&& bucket.object_index == resolved.output_object_index
				&& bucket.stage_index == resolved.output_stage_index;
		});
		if (output_it == output_buckets.end())
		{
			discovered_output_markings_bucket bucket;
			bucket.source = source;
			bucket.object_type = resolved.output_object_type;
			bucket.object_index = resolved.output_object_index;
			bucket.stage_index = resolved.output_stage_index;
			bucket.entries.push_back(resolved);
			output_buckets.push_back(std::move(bucket));
		}
		else
		{
			output_it->entries.push_back(resolved);
		}
	}

	for (const discovered_output_markings_bucket& bucket : output_buckets)
	{
		VkMarkedOffsetsARM* markings = build_marked_offsets(bucket.entries);
		merge_rewrite_markings(data.global_output_rewrite_queue, bucket.source, markings, bucket.object_type, bucket.object_index, bucket.stage_index);
		free_marked_offsets(markings);
	}
}

static void collect_stages_from_sbt_region(const command_execution_data& data, const trackedpipeline& pipeline_data, const VkStridedDeviceAddressRegionKHR& region,
	const char* label, std::unordered_set<uint32_t>& stages, std::vector<discovered_buffer_marking>* discovered = nullptr)
{
	if (region.deviceAddress == 0 || region.size == 0) return;
	if (pipeline_data.raytracing_group_handle_size == 0 || pipeline_data.raytracing_group_handles.empty()) return;
	VkDeviceSize stride = region.stride;
	if (stride == 0) stride = region.size;
	if (stride < pipeline_data.raytracing_group_handle_size || region.size < pipeline_data.raytracing_group_handle_size)
	{
		DLOG("Ray tracing %s region stride/size too small for handle size", label);
		return;
	}
	mapped_address_range mapping;
	if (!map_device_address_range(data, region.deviceAddress, region.size, mapping, label)) return;
	const uint32_t record_count = (uint32_t)(region.size / stride);
	for (uint32_t i = 0; i < record_count; i++)
	{
		const std::byte* handle_ptr = mapping.ptr + (size_t)i * stride;
		const int group_index = find_raytracing_group_index(pipeline_data, handle_ptr);
		if (group_index < 0) continue;
		add_raytracing_group_stages(pipeline_data, (uint32_t)group_index, stages);
		if (!discovered) continue;
		VkMarkingSubTypeARM subtype{};
		subtype.shaderGroupType = get_shader_group_handle_marking_subtype(pipeline_data, (uint32_t)group_index);
		discovered->push_back({
			.buffer_data = mapping.buffer_data,
			.offset = mapping.buffer_offset + (VkDeviceSize)i * stride,
			.size = pipeline_data.raytracing_group_handle_size,
			.type = VK_MARKING_TYPE_SHADER_GROUP_HANDLE_ARM,
			.subtype = subtype,
		});
	}
}

static void collect_acceleration_structure_instance_markings(const command_execution_data& data, VkDeviceAddress address,
	VkDeviceSize primitive_offset, uint32_t primitive_count, const change_source& source, std::vector<discovered_buffer_marking>& discovered)
{
	if (address == 0 || primitive_count == 0) return;
	address += primitive_offset;
	const VkDeviceSize size = (VkDeviceSize)primitive_count * sizeof(VkAccelerationStructureInstanceKHR);
	mapped_address_range mapping;
	if (!map_device_address_range(data, address, size, mapping, "acceleration structure instances")) return;

	VkMarkingSubTypeARM subtype{};
	subtype.deviceAddressType = VK_DEVICE_ADDRESS_TYPE_ACCELERATION_STRUCTURE_ARM;
	uint32_t nonzero_references = 0;
	uint32_t source_covered_references = 0;
	host_write_reference first_source_reference;
	bool have_first_source_reference = false;
	for (uint32_t i = 0; i < primitive_count; i++)
	{
		const VkDeviceSize instance_offset = (VkDeviceSize)i * sizeof(VkAccelerationStructureInstanceKHR);
		const std::byte* instance_ptr = mapping.ptr + instance_offset;
		const VkDeviceSize reference_offset = mapping.buffer_offset + instance_offset + offsetof(VkAccelerationStructureInstanceKHR, accelerationStructureReference);
		host_write_reference source_reference;
		if (mapping.buffer_data->source.try_get_reference(reference_offset, sizeof(VkDeviceAddress), source_reference))
		{
			source_covered_references++;
			if (!have_first_source_reference)
			{
				first_source_reference = source_reference;
				have_first_source_reference = true;
			}
		}
		uint64_t reference = 0;
		memcpy(&reference, instance_ptr + offsetof(VkAccelerationStructureInstanceKHR, accelerationStructureReference), sizeof(reference));
		if (reference == 0) continue;
		nonzero_references++;
		discovered.push_back({
			.buffer_data = mapping.buffer_data,
			.offset = reference_offset,
			.size = sizeof(VkDeviceAddress),
			.type = VK_MARKING_TYPE_DEVICE_ADDRESS_ARM,
			.subtype = subtype,
		});
	}
	if (nonzero_references == 0)
	{
		const std::string source_summary = describe_change_source(source);
		if (have_first_source_reference)
		{
			const std::string first_source_summary = describe_change_source(first_source_reference.source);
			DLOG("Acceleration structure instance range address=0x%llx buffer=%s[%u]+%llu size=%llu primitive_count=%u consumed_by=\"%s\" has only zero references; %u/%u reference slots have source coverage, first_source=\"%s\" first_stage=%u first_object_offset=%lld",
				(unsigned long long)address,
				pretty_print_VkObjectType(mapping.buffer_data->object_type),
				(unsigned)mapping.buffer_data->index,
				(unsigned long long)mapping.buffer_offset,
				(unsigned long long)mapping.size,
				(unsigned)primitive_count,
				source_summary.c_str(),
				(unsigned)source_covered_references,
				(unsigned)primitive_count,
				first_source_summary.c_str(),
				(unsigned)first_source_reference.stage_index,
				(long long)first_source_reference.object_offset);
		}
		else
		{
			DLOG("Acceleration structure instance range address=0x%llx buffer=%s[%u]+%llu size=%llu primitive_count=%u consumed_by=\"%s\" has only zero references and no reference-slot source coverage",
				(unsigned long long)address,
				pretty_print_VkObjectType(mapping.buffer_data->object_type),
				(unsigned)mapping.buffer_data->index,
				(unsigned long long)mapping.buffer_offset,
				(unsigned long long)mapping.size,
				(unsigned)primitive_count,
				source_summary.c_str());
		}
	}
}

static bool read_acceleration_structure_build_range(const command_execution_data& data, VkDeviceAddress address, VkAccelerationStructureBuildRangeInfoKHR& range)
{
	if (address == 0) return false;
	mapped_address_range mapping;
	if (!map_device_address_range(data, address, sizeof(VkAccelerationStructureBuildRangeInfoKHR), mapping, "indirect acceleration structure build range"))
	{
		return false;
	}
	memcpy(&range, mapping.ptr, sizeof(range));
	return true;
}

struct descriptor_buffer_binding_state
{
	trackedbuffer* buffer_data = nullptr;
	VkDeviceSize offset = 0;
	VkDeviceSize size = 0;
	VkBufferUsageFlags usage = 0;
};

static bool descriptor_rewrite_matches_slot(const descriptor_rewrite& payload, VkDescriptorType layout_type,
	const std::byte* descriptor_ptr, VkDeviceSize available)
{
	if (!payload.has_buffer_address_info || payload.capture_bytes.empty()) return false;
	if (layout_type != VK_DESCRIPTOR_TYPE_MUTABLE_EXT && payload.type != layout_type) return false;
	if (payload.capture_bytes.size() > available) return false;
	return memcmp(descriptor_ptr, payload.capture_bytes.data(), payload.capture_bytes.size()) == 0;
}

static bool same_descriptor_resource(const descriptor_rewrite& a, const descriptor_rewrite& b)
{
	// Mutable uniform/storage descriptors may have identical opaque bytes for the same buffer.
	// The concrete type does not change the logical resource used by the simulator.
	return a.buffer_address == b.buffer_address && a.buffer_range == b.buffer_range
		&& a.buffer_format == b.buffer_format;
}

static const descriptor_rewrite* find_descriptor_buffer_resource(const command_execution_data& data,
	const descriptor_buffer_binding_state& descriptor_buffer, VkDeviceSize descriptor_offset, VkDescriptorType layout_type)
{
	if (!descriptor_buffer.buffer_data || descriptor_offset >= descriptor_buffer.buffer_data->size) return nullptr;
	suballoc_location loc = data.device_data.allocator->find_buffer_memory(descriptor_buffer.buffer_data->index);
	if (!loc.mapped) return nullptr;
	const std::byte* descriptor_ptr = reinterpret_cast<const std::byte*>(loc.mapped) + descriptor_offset;
	const VkDeviceSize available = descriptor_buffer.buffer_data->size - descriptor_offset;
	const descriptor_rewrite* found = nullptr;
	for (const descriptor_rewrite& payload : data.pending_descriptor_rewrites)
	{
		if (!descriptor_rewrite_matches_slot(payload, layout_type, descriptor_ptr, available)) continue;
		if (found && !same_descriptor_resource(*found, payload))
		{
			ABORT("Descriptor buffer slot at offset %llu has ambiguous logical buffer resources",
				(unsigned long long)descriptor_offset);
		}
		found = &payload;
	}
	return found;
}

static bool resolve_descriptor_buffer_resource(command_execution_data& data,
	const descriptor_buffer_binding_state& descriptor_buffer, VkDeviceSize descriptor_offset, VkDescriptorType layout_type,
	buffer_access& dst, VkDescriptorType& resolved_type)
{
	const descriptor_rewrite* payload = find_descriptor_buffer_resource(data, descriptor_buffer, descriptor_offset, layout_type);
	if (!payload) return false;

	resolved_type = payload->type;
	if (payload->buffer_address == 0) return true;

	const VkDeviceSize required_size = payload->buffer_range == VK_WHOLE_SIZE ? 1 : payload->buffer_range;
	mapped_address_range mapping;
	if (!map_device_address_range(data, payload->buffer_address, required_size, mapping, "descriptor buffer resource"))
	{
		ABORT("Failed to resolve descriptor buffer resource address 0x%llx type %s",
			(unsigned long long)payload->buffer_address, VkDescriptorType_to_string(payload->type).c_str());
	}
	VkDeviceSize range = payload->buffer_range;
	if (range == VK_WHOLE_SIZE) range = mapping.buffer_data->size - mapping.buffer_offset;
	dst = {
		.buffer_data = mapping.buffer_data,
		.offset = mapping.buffer_offset,
		.size = range,
	};
	return true;
}

static bool resolve_descriptor_buffer_binding(command_execution_data& data,
	const descriptor_buffer_binding_state& descriptor_buffer, VkDeviceSize descriptor_offset, VkDeviceSize binding_end,
	VkDescriptorType layout_type, uint32_t descriptor_count, command_execution_data::simulator_binding& dst,
	VkDescriptorType& resolved_type, std::vector<VkDeviceSize>& descriptor_offsets,
	std::vector<VkDescriptorType>& descriptor_types)
{
	if (descriptor_count == 0 || descriptor_offset >= binding_end) return false;
	const descriptor_rewrite* first = find_descriptor_buffer_resource(data, descriptor_buffer, descriptor_offset, layout_type);
	if (!first) return false;

	VkDeviceSize stride = first->capture_bytes.size();
	if (descriptor_count > 1 && layout_type == VK_DESCRIPTOR_TYPE_MUTABLE_EXT)
	{
		VkDeviceSize candidate_stride = 0;
		const VkDeviceSize max_stride = (binding_end - descriptor_offset - 1) / (descriptor_count - 1);
		std::vector<VkDeviceSize> possible_strides;
		possible_strides.push_back(stride);
		for (const descriptor_rewrite& payload : data.pending_descriptor_rewrites)
		{
			if (!payload.has_buffer_address_info || payload.capture_bytes.empty()) continue;
			possible_strides.push_back(payload.capture_bytes.size());
		}
		const VkDeviceSize binding_span = binding_end - descriptor_offset;
		if (binding_span % descriptor_count == 0) possible_strides.push_back(binding_span / descriptor_count);
		std::sort(possible_strides.begin(), possible_strides.end());
		possible_strides.erase(std::unique(possible_strides.begin(), possible_strides.end()), possible_strides.end());
		for (VkDeviceSize possible_stride : possible_strides)
		{
			if (possible_stride < stride || possible_stride > max_stride) continue;
			bool matches = true;
			for (uint32_t i = 1; i < descriptor_count; i++)
			{
				const VkDeviceSize element_offset = descriptor_offset + possible_stride * i;
				const descriptor_rewrite* payload = find_descriptor_buffer_resource(data, descriptor_buffer, element_offset, layout_type);
				if (!payload)
				{
					matches = false;
					break;
				}
			}
			if (!matches) continue;
			if (candidate_stride != 0) return false;
			candidate_stride = possible_stride;
		}
		if (candidate_stride == 0) return false;
		stride = candidate_stride;
	}

	std::vector<buffer_access> buffers(descriptor_count);
	std::vector<VkDeviceSize> resolved_offsets(descriptor_count);
	std::vector<VkDescriptorType> resolved_types(descriptor_count);
	VkDescriptorType binding_type = VK_DESCRIPTOR_TYPE_MAX_ENUM;
	for (uint32_t i = 0; i < descriptor_count; i++)
	{
		if (i != 0 && stride > (binding_end - descriptor_offset) / i) return false;
		const VkDeviceSize element_offset = descriptor_offset + stride * i;
		if (element_offset >= binding_end) return false;
		VkDescriptorType element_type = VK_DESCRIPTOR_TYPE_MAX_ENUM;
		if (!resolve_descriptor_buffer_resource(data, descriptor_buffer, element_offset, layout_type, buffers[i], element_type)) return false;
		if (binding_type == VK_DESCRIPTOR_TYPE_MAX_ENUM) binding_type = element_type;
		resolved_offsets[i] = element_offset;
		resolved_types[i] = element_type;
	}

	resolved_type = binding_type;
	dst.descriptor_type = resolved_type;
	dst.descriptor_buffer_backed = false;
	dst.buffers = std::move(buffers);
	dst.images.clear();
	dst.opaques.clear();
	descriptor_offsets = std::move(resolved_offsets);
	descriptor_types = std::move(resolved_types);
	return true;
}

static void record_descriptor_buffer_payload(const command_execution_data& data, uint32_t buffer_index, VkDeviceSize offset, VkDescriptorType type)
{
	trackedbuffer& buffer_data = VkBuffer_index.at(buffer_index);
	suballoc_location loc = data.device_data.allocator->find_buffer_memory(buffer_index);
	if (!loc.mapped) return;

	for (const descriptor_rewrite& payload : data.pending_descriptor_rewrites)
	{
		if ((type != VK_DESCRIPTOR_TYPE_MUTABLE_EXT && payload.type != type) || payload.capture_bytes.empty()) continue;
		if (offset > buffer_data.size || payload.capture_bytes.size() > buffer_data.size - offset) continue;
		if (memcmp(loc.mapped + offset, payload.capture_bytes.data(), payload.capture_bytes.size()) != 0) continue;

		auto existing = std::find_if(data.descriptor_buffer_payloads.begin(), data.descriptor_buffer_payloads.end(),
			[&](const descriptor_buffer_payload& entry)
			{
				return entry.buffer_index == buffer_index && entry.offset == offset && entry.type == payload.type
					&& entry.bytes == payload.capture_bytes;
			});
		if (existing != data.descriptor_buffer_payloads.end()) return;

		data.descriptor_buffer_payloads.push_back({
			.buffer_index = buffer_index,
			.offset = offset,
			.type = payload.type,
			.bytes = payload.capture_bytes,
		});
		return;
	}
}

static void apply_push_descriptor_writes(command_execution_data& data, VkPipelineBindPoint pipelineBindPoint, uint32_t set,
	uint32_t descriptorWriteCount, const VkWriteDescriptorSet* pDescriptorWrites)
{
	for (uint32_t i = 0; i < descriptorWriteCount; i++)
	{
		const VkWriteDescriptorSet& write = pDescriptorWrites[i];
		command_execution_data::simulator_binding& dst = data.descriptor_sets[pipelineBindPoint][set][write.dstBinding];
		dst.descriptor_type = write.descriptorType;
		dst.descriptor_buffer_backed = false;
		for (uint32_t j = 0; j < write.descriptorCount; j++)
		{
			const uint32_t array_index = write.dstArrayElement + j;
			switch (write.descriptorType)
			{
			case VK_DESCRIPTOR_TYPE_SAMPLER:
			case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
			case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
			case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
			case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
				{
					if (dst.images.size() <= array_index) dst.images.resize(array_index + 1);
					image_access access { nullptr, write.pImageInfo[j].imageLayout };
					if (write.pImageInfo[j].imageView != VK_NULL_HANDLE)
					{
						const uint32_t view_index = index_to_VkImageView.index(write.pImageInfo[j].imageView);
						auto& view_data = VkImageView_index.at(view_index);
						access.image_data = &VkImage_index.at(view_data.image_index);
					}
					dst.images[array_index] = access;
				}
				break;
			case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
			case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
			case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
			case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
				{
					if (dst.buffers.size() <= array_index) dst.buffers.resize(array_index + 1);
					buffer_access access;
					if (write.pBufferInfo[j].buffer != VK_NULL_HANDLE)
					{
						const uint32_t buffer_index = index_to_VkBuffer.index(write.pBufferInfo[j].buffer);
						access.buffer_data = &VkBuffer_index.at(buffer_index);
						access.offset = write.pBufferInfo[j].offset;
						access.size = write.pBufferInfo[j].range;
						if (access.size == VK_WHOLE_SIZE) access.size = access.buffer_data->size - access.offset;
					}
					dst.buffers[array_index] = access;
				}
				break;
			case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
			case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
				{
					if (dst.buffers.size() <= array_index) dst.buffers.resize(array_index + 1);
					buffer_access access;
					if (write.pTexelBufferView[j] != VK_NULL_HANDLE)
					{
						const uint32_t view_index = index_to_VkBufferView.index(write.pTexelBufferView[j]);
						auto& view_data = VkBufferView_index.at(view_index);
						access.buffer_data = &VkBuffer_index.at(view_data.buffer_index);
						access.offset = view_data.offset;
						access.size = view_data.range;
						if (access.size == VK_WHOLE_SIZE) access.size = access.buffer_data->size - access.offset;
					}
					dst.buffers[array_index] = access;
				}
				break;
			case VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR:
				{
					auto* acceleration_structures = (const VkWriteDescriptorSetAccelerationStructureKHR*)find_extension(write.pNext,
						VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR);
					assert(acceleration_structures);
					assert(acceleration_structures->accelerationStructureCount == write.descriptorCount);
					if (dst.opaques.size() <= array_index) dst.opaques.resize(array_index + 1);
					uint64_t opaque_value = 0;
					if (acceleration_structures->pAccelerationStructures[j] != VK_NULL_HANDLE)
					{
						const uint32_t as_index = index_to_VkAccelerationStructureKHR.index(
							acceleration_structures->pAccelerationStructures[j]);
						auto& as_data = VkAccelerationStructureKHR_index.at(as_index);
						opaque_value = as_data.capture_device_address;
						if (opaque_value == 0) opaque_value = (uint64_t)acceleration_structures->pAccelerationStructures[j];
					}
					dst.opaques[array_index] = opaque_value;
				}
				break;
			default:
				assert(false);
				break;
			}
		}
	}
}

static void free_push_descriptor_writes(uint32_t descriptorWriteCount, VkWriteDescriptorSet* pDescriptorWrites)
{
	for (uint32_t i = 0; i < descriptorWriteCount; i++)
	{
		free((void*)pDescriptorWrites[i].pImageInfo);
		free((void*)pDescriptorWrites[i].pBufferInfo);
		free((void*)pDescriptorWrites[i].pTexelBufferView);
		if (pDescriptorWrites[i].descriptorType == VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR)
		{
			auto* acceleration_structures = (VkWriteDescriptorSetAccelerationStructureKHR*)pDescriptorWrites[i].pNext;
			free((void*)acceleration_structures->pAccelerationStructures);
			free(acceleration_structures);
		}
	}
	free(pDescriptorWrites);
}

void clear_simulator_commands(trackedcmdbuffer& command_buffer_data)
{
	for (const trackedcommand& c : command_buffer_data.commands)
	{
		switch (c.id)
		{
		case VKCMDBINDDESCRIPTORSETS:
			free(c.data.bind_descriptorsets.pDescriptorSets);
			free(c.data.bind_descriptorsets.pDynamicOffsets);
			break;
		case VKCMDBINDDESCRIPTORBUFFERSEXT:
			free(c.data.bind_descriptor_buffers_ext.addresses);
			free(c.data.bind_descriptor_buffers_ext.usages);
			break;
		case VKCMDSETDESCRIPTORBUFFEROFFSETSEXT:
			free(c.data.set_descriptor_buffer_offsets_ext.pBufferIndices);
			free(c.data.set_descriptor_buffer_offsets_ext.pOffsets);
			break;
		case VKCMDPUSHDESCRIPTORSETKHR:
			free_push_descriptor_writes(c.data.push_descriptorset.descriptorWriteCount,
				c.data.push_descriptorset.pDescriptorWrites);
			break;
		case VKCMDCOPYBUFFER:
			free(c.data.copy_buffer.pRegions);
			break;
		case VKCMDUPDATEBUFFER:
			free(c.data.update_buffer.values);
			break;
		case VKCMDPUSHCONSTANTS:
		case VKCMDPUSHCONSTANTS2KHR:
			free(c.data.push_constants.values);
			break;
		case VKCMDBINDSHADERSEXT:
			free(c.data.bind_shaders_ext.shader_types);
			free(c.data.bind_shaders_ext.shader_objects);
			break;
		case VKCMDEXECUTECOMMANDS:
			free(c.data.execute_commands.command_buffer_indices);
			break;
		case VKCMDBUILDACCELERATIONSTRUCTURESKHR:
			free(c.data.build_acceleration_structures.instance_addresses);
			free(c.data.build_acceleration_structures.primitive_offsets);
			free(c.data.build_acceleration_structures.primitive_counts);
			free(c.data.build_acceleration_structures.indirect_range_addresses);
			break;
		default:
			break;
		}
	}
	command_buffer_data.commands.clear();
}

static void merge_execution_stats(command_execution_data& dst, const command_execution_data& src)
{
	dst.stats.commands += src.stats.commands;
	dst.stats.execution_commands += src.stats.execution_commands;
	dst.stats.total_shader_setup_time += src.stats.total_shader_setup_time;
	dst.stats.total_descriptor_setup_time += src.stats.total_descriptor_setup_time;
	dst.stats.total_physical_address_setup_time += src.stats.total_physical_address_setup_time;
	dst.stats.total_range_lookup_time += src.stats.total_range_lookup_time;
	dst.stats.total_init_time += src.stats.total_init_time;
	dst.stats.total_spirv_run_time += src.stats.total_spirv_run_time;
	dst.stats.total_shader_result_time += src.stats.total_shader_result_time;
	if (src.stats.slowest.run_time_ns > dst.stats.slowest.run_time_ns)
	{
		dst.stats.slowest = src.stats.slowest;
	}
}

bool execute_commands(command_execution_data& data)
{
	std::vector<std::byte> push_constants; // current state of the push constants
	host_write_regions push_constant_sources;
	uint32_t compute_pipeline_bound = CONTAINER_INVALID_INDEX; // currently bound pipeline
	uint32_t data_graph_pipeline_bound = CONTAINER_INVALID_INDEX; // currently bound pipeline
	std::unordered_map<VkShaderStageFlagBits, uint32_t> shader_objects;
	uint32_t graphics_pipeline_bound = CONTAINER_INVALID_INDEX; // currently bound pipeline
	uint32_t raytracing_pipeline_bound = CONTAINER_INVALID_INDEX; // currently bound pipeline
	std::vector<descriptor_buffer_binding_state> descriptor_buffers;
	for (const auto& c : data.cmdbuffer_data.commands)
	{
		data.stats.commands++;
		switch (c.id)
		{
		case VKCMDBINDDESCRIPTORSETS:
			{
			auto& descriptor_sets = data.descriptor_sets[c.data.bind_descriptorsets.pipelineBindPoint];
			const trackedpipelinelayout* layout_data = nullptr;
			if (c.data.bind_descriptorsets.layout != VK_NULL_HANDLE)
			{
				const uint32_t pipeline_layout_index = index_to_VkPipelineLayout.index(c.data.bind_descriptorsets.layout);
				if (pipeline_layout_index != CONTAINER_INVALID_INDEX) layout_data = &VkPipelineLayout_index.at(pipeline_layout_index);
			}
			uint32_t dynamic_offset_index = 0;
			for (uint32_t i = 0; i < c.data.bind_descriptorsets.descriptorSetCount; i++)
			{
				uint32_t set = c.data.bind_descriptorsets.firstSet + i;
				auto& tds = VkDescriptorSet_index.at(c.data.bind_descriptorsets.pDescriptorSets[i]); // is index now
				descriptor_sets[set].clear();
				const trackeddescriptorsetlayout* set_layout_data = nullptr;
				if (layout_data && set < layout_data->layout_indices.size())
				{
					const uint32_t set_layout_index = layout_data->layout_indices[set];
					if (set_layout_index != CONTAINER_INVALID_INDEX) set_layout_data = &VkDescriptorSetLayout_index.at(set_layout_index);
				}
				for (const auto& pair : tds.bound_buffers)
				{
					const uint32_t binding = descriptor_binding_slot_binding(pair.first);
					const uint32_t array_index = descriptor_binding_slot_array_index(pair.first);
					command_execution_data::simulator_binding& dst = descriptor_sets[set][binding];
					if (set_layout_data)
					{
						auto type_it = set_layout_data->binding_types.find(binding);
						if (type_it != set_layout_data->binding_types.end()) dst.descriptor_type = type_it->second;
						auto count_it = set_layout_data->binding_counts.find(binding);
						if (count_it != set_layout_data->binding_counts.end() && dst.buffers.size() < count_it->second) dst.buffers.resize(count_it->second);
					}
					if (dst.buffers.size() <= array_index) dst.buffers.resize(array_index + 1);
					dst.buffers[array_index] = pair.second;
				}
				for (const auto& pair : tds.bound_images)
				{
					const uint32_t binding = descriptor_binding_slot_binding(pair.first);
					const uint32_t array_index = descriptor_binding_slot_array_index(pair.first);
					command_execution_data::simulator_binding& dst = descriptor_sets[set][binding];
					if (set_layout_data)
					{
						auto type_it = set_layout_data->binding_types.find(binding);
						if (type_it != set_layout_data->binding_types.end()) dst.descriptor_type = type_it->second;
						auto count_it = set_layout_data->binding_counts.find(binding);
						if (count_it != set_layout_data->binding_counts.end() && dst.images.size() < count_it->second) dst.images.resize(count_it->second);
					}
					if (dst.images.size() <= array_index) dst.images.resize(array_index + 1);
					dst.images[array_index] = pair.second;
				}
				for (const auto& pair : tds.bound_opaque_descriptors)
				{
					const uint32_t binding = descriptor_binding_slot_binding(pair.first);
					const uint32_t array_index = descriptor_binding_slot_array_index(pair.first);
					command_execution_data::simulator_binding& dst = descriptor_sets[set][binding];
					if (set_layout_data)
					{
						auto type_it = set_layout_data->binding_types.find(binding);
						if (type_it != set_layout_data->binding_types.end()) dst.descriptor_type = type_it->second;
						auto count_it = set_layout_data->binding_counts.find(binding);
						if (count_it != set_layout_data->binding_counts.end() && dst.opaques.size() < count_it->second) dst.opaques.resize(count_it->second);
					}
					if (dst.opaques.size() <= array_index) dst.opaques.resize(array_index + 1);
					dst.opaques[array_index] = pair.second;
				}
				for (const auto& pair : tds.dynamic_buffers)
				{
					buffer_access access;
					const uint32_t binding = descriptor_binding_slot_binding(pair.first);
					const uint32_t array_index = descriptor_binding_slot_array_index(pair.first);
					if (pair.second.buffer == VK_NULL_HANDLE) continue;
					const uint32_t buffer_index = index_to_VkBuffer.index(pair.second.buffer);
					auto& buffer_data = VkBuffer_index.at(buffer_index);
					access.buffer_data = &buffer_data;
					access.offset = pair.second.offset;
					if (c.data.bind_descriptorsets.pDynamicOffsets)
					{
						assert(c.data.bind_descriptorsets.dynamicOffsetCount > dynamic_offset_index);
						access.offset += c.data.bind_descriptorsets.pDynamicOffsets[dynamic_offset_index];
					}
					access.size = pair.second.range;
					if (access.size == VK_WHOLE_SIZE) access.size = buffer_data.size - access.offset;
					command_execution_data::simulator_binding& dst = descriptor_sets[set][binding];
					dst.descriptor_type = set_layout_data ? set_layout_data->binding_types.at(binding) : VK_DESCRIPTOR_TYPE_MAX_ENUM;
					if (set_layout_data)
					{
						auto count_it = set_layout_data->binding_counts.find(binding);
						if (count_it != set_layout_data->binding_counts.end() && dst.buffers.size() < count_it->second) dst.buffers.resize(count_it->second);
					}
					if (dst.buffers.size() <= array_index) dst.buffers.resize(array_index + 1);
					dst.buffers[array_index] = access;
					dynamic_offset_index++;
				}
			}
			}
			break;
		case VKCMDBINDDESCRIPTORBUFFERSEXT:
			descriptor_buffers.clear();
			descriptor_buffers.resize(c.data.bind_descriptor_buffers_ext.bufferCount);
			for (uint32_t i = 0; i < c.data.bind_descriptor_buffers_ext.bufferCount; i++)
			{
				mapped_address_range mapping;
				if (map_device_address_range(data, c.data.bind_descriptor_buffers_ext.addresses[i], 1, mapping, "descriptor buffer binding"))
				{
					descriptor_buffers[i].buffer_data = mapping.buffer_data;
					descriptor_buffers[i].offset = mapping.buffer_offset;
					descriptor_buffers[i].size = mapping.buffer_data->size - mapping.buffer_offset;
					descriptor_buffers[i].usage = c.data.bind_descriptor_buffers_ext.usages[i];
				}
			}
			break;
		case VKCMDSETDESCRIPTORBUFFEROFFSETSEXT:
			{
				auto& descriptor_sets = data.descriptor_sets[c.data.set_descriptor_buffer_offsets_ext.pipelineBindPoint];
				const uint32_t layout_index = index_to_VkPipelineLayout.index(c.data.set_descriptor_buffer_offsets_ext.layout);
				if (layout_index == CONTAINER_INVALID_INDEX) break;
				const trackedpipelinelayout& layout_data = VkPipelineLayout_index.at(layout_index);
				for (uint32_t i = 0; i < c.data.set_descriptor_buffer_offsets_ext.setCount; i++)
				{
					const uint32_t set = c.data.set_descriptor_buffer_offsets_ext.firstSet + i;
					if (set >= layout_data.descriptor_set_layout_count()) continue;
					const uint32_t binding_index = c.data.set_descriptor_buffer_offsets_ext.pBufferIndices ? c.data.set_descriptor_buffer_offsets_ext.pBufferIndices[i] : 0;
					if (binding_index >= descriptor_buffers.size()) continue;
					const descriptor_buffer_binding_state& descriptor_buffer = descriptor_buffers[binding_index];
					if (!descriptor_buffer.buffer_data) continue;
					const VkDeviceSize set_offset = c.data.set_descriptor_buffer_offsets_ext.pOffsets ? c.data.set_descriptor_buffer_offsets_ext.pOffsets[i] : 0;
					uint32_t set_layout_index = CONTAINER_INVALID_INDEX;
					if (set < layout_data.layout_indices.size()) set_layout_index = layout_data.layout_indices[set];
					if (set_layout_index == CONTAINER_INVALID_INDEX && set < layout_data.layouts.size())
					{
						set_layout_index = index_to_VkDescriptorSetLayout.index(layout_data.layouts[set]);
					}
					if (set_layout_index == CONTAINER_INVALID_INDEX) continue;
					const trackeddescriptorsetlayout& set_layout_data = VkDescriptorSetLayout_index.at(set_layout_index);
					for (const auto& binding_pair : set_layout_data.binding_types)
					{
						const uint32_t binding = binding_pair.first;
						const auto offset_it = set_layout_data.offsets.find(binding);
						const VkDeviceSize binding_offset = offset_it != set_layout_data.offsets.end() ? offset_it->second : 0;
						const VkDeviceSize descriptor_offset = descriptor_buffer.offset + set_offset + binding_offset;
						if (descriptor_offset >= descriptor_buffer.buffer_data->size) continue;
						command_execution_data::simulator_binding& dst = descriptor_sets[set][binding];
						VkDescriptorType descriptor_type = binding_pair.second;
						uint32_t descriptor_count = 1;
						auto count_it = set_layout_data.binding_counts.find(binding);
						if (count_it != set_layout_data.binding_counts.end()) descriptor_count = count_it->second;
						VkDeviceSize binding_end = descriptor_buffer.buffer_data->size;
						for (const auto& candidate : set_layout_data.offsets)
						{
							if (candidate.second <= binding_offset) continue;
							const VkDeviceSize candidate_end = descriptor_buffer.offset + set_offset + candidate.second;
							if (candidate_end < binding_end) binding_end = candidate_end;
						}
						if (set_layout_data.size > binding_offset)
						{
							const VkDeviceSize layout_end = descriptor_buffer.offset + set_offset + set_layout_data.size;
							if (layout_end < binding_end) binding_end = layout_end;
						}
						std::vector<VkDeviceSize> descriptor_offsets;
						std::vector<VkDescriptorType> descriptor_types;
						if (!resolve_descriptor_buffer_binding(data, descriptor_buffer, descriptor_offset, binding_end,
							binding_pair.second, descriptor_count, dst, descriptor_type, descriptor_offsets, descriptor_types))
						{
							dst.descriptor_type = binding_pair.second;
							dst.descriptor_buffer_backed = true;
							dst.buffers.clear();
							dst.images.clear();
							dst.opaques.clear();
							dst.buffers.push_back({
								.buffer_data = descriptor_buffer.buffer_data,
								.offset = descriptor_offset,
								.size = descriptor_buffer.buffer_data->size - descriptor_offset,
							});
							descriptor_offsets.clear();
							descriptor_types.clear();
							descriptor_offsets.push_back(descriptor_offset);
							descriptor_types.push_back(descriptor_type);
						}
						std::vector<discovered_buffer_marking> discovered_markings;
						for (size_t element = 0; element < descriptor_offsets.size(); element++)
						{
							const VkDeviceSize element_offset = descriptor_offsets[element];
							const VkDescriptorType element_type = descriptor_types[element];
							VkMarkingSubTypeARM subtype{};
							subtype.descriptorType = element_type;
							discovered_markings.push_back({
								.buffer_data = descriptor_buffer.buffer_data,
								.offset = element_offset,
								.size = 1,
								.type = VK_MARKING_TYPE_DESCRIPTOR_ARM,
								.subtype = subtype,
							});
							record_descriptor_buffer_payload(data, descriptor_buffer.buffer_data->index, element_offset, element_type);
						}
						merge_discovered_markings(data, discovered_markings);
					}
				}
			}
			break;
		case VKCMDFILLBUFFER:
			{
				suballoc_location sub = data.device_data.allocator->find_buffer_memory(c.data.fill_buffer.buffer_index);
				trackedbuffer& dst_buffer = VkBuffer_index.at(c.data.fill_buffer.buffer_index);
				if (c.data.fill_buffer.offset > dst_buffer.size)
				{
					ABORT("vkCmdFillBuffer simulator offset exceeds Buffer[%u] size", c.data.fill_buffer.buffer_index);
				}
				const VkDeviceSize size = c.data.fill_buffer.size == VK_WHOLE_SIZE
					? dst_buffer.size - c.data.fill_buffer.offset : c.data.fill_buffer.size;
				if (size > dst_buffer.size - c.data.fill_buffer.offset)
				{
					ABORT("vkCmdFillBuffer simulator range exceeds Buffer[%u] size", c.data.fill_buffer.buffer_index);
				}
				char* destination = sub.mapped + c.data.fill_buffer.offset;
				for (VkDeviceSize offset = 0; offset < size; offset += sizeof(uint32_t))
				{
					memcpy(destination + offset, &c.data.fill_buffer.value, sizeof(uint32_t));
				}
				dst_buffer.source.register_source(c.data.fill_buffer.offset, size, c.source,
					1, 0, dst_buffer.object_type, dst_buffer.index);
			}
			break;
		case VKCMDCOPYBUFFER:
			{
				suballoc_location src = data.device_data.allocator->find_buffer_memory(c.data.copy_buffer.src_buffer_index);
				suballoc_location dst = data.device_data.allocator->find_buffer_memory(c.data.copy_buffer.dst_buffer_index);
				trackedbuffer& src_buffer = VkBuffer_index.at(c.data.copy_buffer.src_buffer_index);
				trackedbuffer& dst_buffer = VkBuffer_index.at(c.data.copy_buffer.dst_buffer_index);
				for (uint32_t i = 0; i < c.data.copy_buffer.regionCount; i++)
				{
					VkBufferCopy& r = c.data.copy_buffer.pRegions[i];
					memcpy(dst.mapped + r.dstOffset, src.mapped + r.srcOffset, r.size);
					dst_buffer.source.copy_sources(src_buffer.source, r.dstOffset, r.srcOffset, r.size);
				}
			}
			break;
		case VKCMDUPDATEBUFFER:
			{
				suballoc_location sub = data.device_data.allocator->find_buffer_memory(c.data.update_buffer.buffer_index);
				trackedbuffer& dst_buffer = VkBuffer_index.at(c.data.update_buffer.buffer_index);
				memcpy(sub.mapped + c.data.update_buffer.offset, c.data.update_buffer.values, c.data.update_buffer.size);
				dst_buffer.source.register_source(c.data.update_buffer.offset, c.data.update_buffer.size, c.source,
					1, 0, dst_buffer.object_type, dst_buffer.index);
			}
			break;
		case VKCMDPUSHCONSTANTS:
		case VKCMDPUSHCONSTANTS2KHR:
			if (data.push_constants.size() < c.data.push_constants.offset + c.data.push_constants.size) data.push_constants.resize(c.data.push_constants.offset + c.data.push_constants.size);
			memcpy(data.push_constants.data() + c.data.push_constants.offset, c.data.push_constants.values, c.data.push_constants.size);
			data.push_constant_sources.register_source(c.data.push_constants.offset, c.data.push_constants.size, c.source);
			break;
		case VKCMDEXECUTECOMMANDS:
			if (data.secondary_command_buffer_depth > 0)
			{
				DLOG("Ignoring nested vkCmdExecuteCommands in secondary command buffer %u", (unsigned)data.cmdbuffer_data.index);
				break;
			}
			for (uint32_t i = 0; i < c.data.execute_commands.commandBufferCount; i++)
			{
				const uint32_t secondary_index = c.data.execute_commands.command_buffer_indices[i];
				if (secondary_index >= VkCommandBuffer_index.size())
				{
					DLOG("Ignoring invalid secondary command buffer index %u", (unsigned)secondary_index);
					continue;
				}
				command_execution_data secondary_data {
					.device_data = data.device_data,
					.cmdbuffer_data = VkCommandBuffer_index.at(secondary_index),
					.device_address_remapping = data.device_address_remapping,
					.global_output_rewrite_queue = data.global_output_rewrite_queue,
					.pending_descriptor_rewrites = data.pending_descriptor_rewrites,
					.descriptor_buffer_payloads = data.descriptor_buffer_payloads,
					.secondary_command_buffer_depth = data.secondary_command_buffer_depth + 1,
				};
				execute_commands(secondary_data);
				merge_execution_stats(data, secondary_data);
			}
			break;
		case VKCMDBINDPIPELINE:
			if (c.data.bind_pipeline.pipelineBindPoint == VK_PIPELINE_BIND_POINT_GRAPHICS) graphics_pipeline_bound = c.data.bind_pipeline.pipeline_index;
			else if (c.data.bind_pipeline.pipelineBindPoint == VK_PIPELINE_BIND_POINT_COMPUTE)
			{
				compute_pipeline_bound = c.data.bind_pipeline.pipeline_index;
			}
			else if (c.data.bind_pipeline.pipelineBindPoint == VK_PIPELINE_BIND_POINT_DATA_GRAPH_ARM) data_graph_pipeline_bound = c.data.bind_pipeline.pipeline_index;
			else if (c.data.bind_pipeline.pipelineBindPoint == VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR) raytracing_pipeline_bound = c.data.bind_pipeline.pipeline_index;
			break;
		case VKCMDPUSHDESCRIPTORSETKHR:
			apply_push_descriptor_writes(data, c.data.push_descriptorset.pipelineBindPoint, c.data.push_descriptorset.set,
				c.data.push_descriptorset.descriptorWriteCount,
				c.data.push_descriptorset.pDescriptorWrites);
			break;
		case VKCMDBINDSHADERSEXT:
			for (uint32_t i = 0; i < c.data.bind_shaders_ext.stageCount; i++)
			{
				if (c.data.bind_shaders_ext.shader_objects[i] != CONTAINER_NULL_VALUE) shader_objects[c.data.bind_shaders_ext.shader_types[i]] = c.data.bind_shaders_ext.shader_objects[i];
				else shader_objects.erase(c.data.bind_shaders_ext.shader_types[i]); // explicit unbind
			}
			break;
		case VKCMDDISPATCH: // proxy for all compute commands
		{
			trackedcommand::compute_dispatch dispatch = c.dispatch;
			if (dispatch.command == VKCMDDISPATCHINDIRECT)
			{
				const trackedbuffer& buffer = VkBuffer_index.at(dispatch.buffer_index);
				if (dispatch.offset > buffer.size || sizeof(dispatch.groups) > buffer.size - dispatch.offset)
				{
					ABORT("Compute indirect dispatch arguments exceed buffer %u", dispatch.buffer_index);
				}
				suballoc_location loc = data.device_data.allocator->find_buffer_memory(dispatch.buffer_index);
				assert(loc.mapped);
				memcpy(&dispatch.groups, (const std::byte*)loc.mapped + dispatch.offset, sizeof(dispatch.groups));
			}
			else if (dispatch.command == VKCMDDISPATCHINDIRECT2KHR)
			{
				mapped_address_range arguments;
				if (!map_device_address_range(data, dispatch.address, sizeof(dispatch.groups), arguments, "compute indirect dispatch"))
				{
					ABORT("Cannot resolve compute indirect dispatch arguments at 0x%llx", (unsigned long long)dispatch.address);
				}
				memcpy(&dispatch.groups, arguments.ptr, sizeof(dispatch.groups));
			}
			else if (dispatch.command != VKCMDDISPATCH && dispatch.command != VKCMDDISPATCHBASE)
			{
				ABORT("Compute dispatch command %u is unsupported by simulation", (unsigned)dispatch.command);
			}
			if (dispatch.groups.x == 0 || dispatch.groups.y == 0 || dispatch.groups.z == 0) break;
			data.stats.execution_commands++;
			if (compute_pipeline_bound != CONTAINER_INVALID_INDEX) // old style pipeline
			{
				auto& pipeline_data = VkPipeline_index.at(compute_pipeline_bound);
				assert(pipeline_data.shader_stages.size() == 1);
				assert(pipeline_data.shader_stages[0].stage == VK_SHADER_STAGE_COMPUTE_BIT);
				pipeline_data.shader_stages[0].calls++;
				run_spirv(data, pipeline_data.shader_stages[0], c.source,
					VK_PIPELINE_BIND_POINT_COMPUTE, compute_pipeline_bound, false, &dispatch);
			}
			else // shader objects
			{
				auto& shader_object_data = VkShaderEXT_index.at(shader_objects.at(VK_SHADER_STAGE_COMPUTE_BIT));
				shader_object_data.stage.calls++;
				run_spirv(data, shader_object_data.stage, c.source,
					VK_PIPELINE_BIND_POINT_MAX_ENUM, shader_object_data.index, true, &dispatch);
			}
			break;
		}
		case VKCMDDISPATCHDATAGRAPHARM:
			data.stats.execution_commands++;
			{
				const uint32_t session_index = c.data.dispatch_data_graph.session_index;
				if (session_index == CONTAINER_INVALID_INDEX) break;
				auto& session_data = VkDataGraphPipelineSessionARM_index.at(session_index);
				if (session_data.pipeline_index == CONTAINER_INVALID_INDEX) break;
				if (data_graph_pipeline_bound != CONTAINER_INVALID_INDEX && data_graph_pipeline_bound != session_data.pipeline_index)
				{
					DLOG("Data graph session %u dispatch uses pipeline %u while %u is currently bound",
						(unsigned)session_index, (unsigned)session_data.pipeline_index, (unsigned)data_graph_pipeline_bound);
				}
				auto& pipeline_data = VkPipeline_index.at(session_data.pipeline_index);
				// Count invocations here; GraphARM SPIR-V execution is still handled separately.
				for (auto& stage : pipeline_data.shader_stages)
				{
					stage.calls++;
				}
			}
			break;
		case VKCMDDRAW: // proxy for all draw commands
			data.stats.execution_commands++;
			if (graphics_pipeline_bound != CONTAINER_INVALID_INDEX) // old style pipeline
			{
				auto& pipeline_data = VkPipeline_index.at(graphics_pipeline_bound);
				for (auto& stage : pipeline_data.shader_stages)
				{
					if (stage.stage == VK_SHADER_STAGE_COMPUTE_BIT) continue;
					stage.calls++;
					run_spirv(data, stage, c.source,
						VK_PIPELINE_BIND_POINT_GRAPHICS, graphics_pipeline_bound, false);
				}
			}
			else for (auto& pair : shader_objects) // shader objects
			{
				if (pair.first == VK_SHADER_STAGE_COMPUTE_BIT) continue;
				auto& shader_object_data = VkShaderEXT_index.at(pair.second);
				shader_stage& stage = shader_object_data.stage;
				assert(pair.first == stage.stage);
				stage.calls++;
				run_spirv(data, stage, c.source,
					VK_PIPELINE_BIND_POINT_MAX_ENUM, shader_object_data.index, true);
			}
			break;
		case VKCMDBUILDACCELERATIONSTRUCTURESKHR:
			{
				std::vector<discovered_buffer_marking> discovered_markings;
				for (uint32_t i = 0; i < c.data.build_acceleration_structures.instance_count; i++)
				{
					VkDeviceSize primitive_offset = c.data.build_acceleration_structures.primitive_offsets[i];
					uint32_t primitive_count = c.data.build_acceleration_structures.primitive_counts[i];
					const VkDeviceAddress indirect_range_address = c.data.build_acceleration_structures.indirect_range_addresses[i];
					if (indirect_range_address != 0)
					{
						VkAccelerationStructureBuildRangeInfoKHR range = {};
						if (!read_acceleration_structure_build_range(data, indirect_range_address, range)) continue;
						primitive_offset = range.primitiveOffset;
						primitive_count = range.primitiveCount;
					}
					collect_acceleration_structure_instance_markings(data,
						c.data.build_acceleration_structures.instance_addresses[i],
						primitive_offset,
						primitive_count,
						c.source,
						discovered_markings);
				}
				merge_discovered_markings(data, discovered_markings);
			}
			break;
		case VKCMDTRACERAYSKHR: // proxy for all raytracing commands
			data.stats.execution_commands++;
			{
				if (raytracing_pipeline_bound == CONTAINER_INVALID_INDEX) break;
				auto& pipeline_data = VkPipeline_index.at(raytracing_pipeline_bound);
				if (pipeline_data.shader_stages.empty()) break;
				if (!c.trace_rays_valid)
				{
					for (auto& stage : pipeline_data.shader_stages)
					{
						stage.calls++;
						run_spirv(data, stage, c.source,
							VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, raytracing_pipeline_bound, false);
					}
					break;
				}

				VkStridedDeviceAddressRegionKHR raygen = c.data.trace_rays.raygen;
				VkStridedDeviceAddressRegionKHR miss = c.data.trace_rays.miss;
				VkStridedDeviceAddressRegionKHR hit = c.data.trace_rays.hit;
				VkStridedDeviceAddressRegionKHR callable = c.data.trace_rays.callable;
				uint32_t width = c.data.trace_rays.width;
				uint32_t height = c.data.trace_rays.height;
				uint32_t depth = c.data.trace_rays.depth;
				std::vector<discovered_buffer_marking> discovered_markings;

				if (c.data.trace_rays.mode == trackedcommand::TRACE_RAYS_INDIRECT)
				{
					mapped_address_range mapping;
					if (map_device_address_range(data, c.data.trace_rays.indirect_device_address, sizeof(VkTraceRaysIndirectCommandKHR), mapping, "indirect"))
					{
						const VkTraceRaysIndirectCommandKHR* indirect = reinterpret_cast<const VkTraceRaysIndirectCommandKHR*>(mapping.ptr);
						width = indirect->width;
						height = indirect->height;
						depth = indirect->depth;
					}
					else
					{
						DLOG("Ray tracing indirect command could not be read");
					}
				}
				else if (c.data.trace_rays.mode == trackedcommand::TRACE_RAYS_INDIRECT2)
				{
					mapped_address_range mapping;
					if (map_device_address_range(data, c.data.trace_rays.indirect_device_address, sizeof(VkTraceRaysIndirectCommand2KHR), mapping, "indirect2"))
					{
						const VkTraceRaysIndirectCommand2KHR* indirect = reinterpret_cast<const VkTraceRaysIndirectCommand2KHR*>(mapping.ptr);
						VkMarkingSubTypeARM address_subtype{};
						address_subtype.deviceAddressType = VK_DEVICE_ADDRESS_TYPE_BUFFER_ARM;
						raygen.deviceAddress = indirect->raygenShaderRecordAddress;
						raygen.size = indirect->raygenShaderRecordSize;
						raygen.stride = indirect->raygenShaderRecordSize;
						if (indirect->raygenShaderRecordAddress != 0)
						{
							discovered_markings.push_back({
								.buffer_data = mapping.buffer_data,
								.offset = mapping.buffer_offset + offsetof(VkTraceRaysIndirectCommand2KHR, raygenShaderRecordAddress),
								.size = sizeof(VkDeviceAddress),
								.type = VK_MARKING_TYPE_DEVICE_ADDRESS_ARM,
								.subtype = address_subtype,
							});
						}
						miss.deviceAddress = indirect->missShaderBindingTableAddress;
						miss.size = indirect->missShaderBindingTableSize;
						miss.stride = indirect->missShaderBindingTableStride;
						if (indirect->missShaderBindingTableAddress != 0)
						{
							discovered_markings.push_back({
								.buffer_data = mapping.buffer_data,
								.offset = mapping.buffer_offset + offsetof(VkTraceRaysIndirectCommand2KHR, missShaderBindingTableAddress),
								.size = sizeof(VkDeviceAddress),
								.type = VK_MARKING_TYPE_DEVICE_ADDRESS_ARM,
								.subtype = address_subtype,
							});
						}
						hit.deviceAddress = indirect->hitShaderBindingTableAddress;
						hit.size = indirect->hitShaderBindingTableSize;
						hit.stride = indirect->hitShaderBindingTableStride;
						if (indirect->hitShaderBindingTableAddress != 0)
						{
							discovered_markings.push_back({
								.buffer_data = mapping.buffer_data,
								.offset = mapping.buffer_offset + offsetof(VkTraceRaysIndirectCommand2KHR, hitShaderBindingTableAddress),
								.size = sizeof(VkDeviceAddress),
								.type = VK_MARKING_TYPE_DEVICE_ADDRESS_ARM,
								.subtype = address_subtype,
							});
						}
						callable.deviceAddress = indirect->callableShaderBindingTableAddress;
						callable.size = indirect->callableShaderBindingTableSize;
						callable.stride = indirect->callableShaderBindingTableStride;
						if (indirect->callableShaderBindingTableAddress != 0)
						{
							discovered_markings.push_back({
								.buffer_data = mapping.buffer_data,
								.offset = mapping.buffer_offset + offsetof(VkTraceRaysIndirectCommand2KHR, callableShaderBindingTableAddress),
								.size = sizeof(VkDeviceAddress),
								.type = VK_MARKING_TYPE_DEVICE_ADDRESS_ARM,
								.subtype = address_subtype,
							});
						}
						width = indirect->width;
						height = indirect->height;
						depth = indirect->depth;
					}
					else
					{
						DLOG("Ray tracing indirect2 command could not be read");
					}
				}

				std::unordered_set<uint32_t> stages_to_run;
				collect_stages_from_sbt_region(data, pipeline_data, raygen, "raygen", stages_to_run, &discovered_markings);
				collect_stages_from_sbt_region(data, pipeline_data, miss, "miss", stages_to_run, &discovered_markings);
				collect_stages_from_sbt_region(data, pipeline_data, hit, "hit", stages_to_run, &discovered_markings);
				collect_stages_from_sbt_region(data, pipeline_data, callable, "callable", stages_to_run, &discovered_markings);
				merge_discovered_markings(data, discovered_markings);

				if (stages_to_run.empty())
				{
					for (auto& stage : pipeline_data.shader_stages)
					{
						stage.calls++;
						run_spirv(data, stage, c.source,
							VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, raytracing_pipeline_bound, false);
					}
				}
				else
				{
					for (uint32_t stage_index : stages_to_run)
					{
						pipeline_data.shader_stages[stage_index].calls++;
						run_spirv(data, pipeline_data.shader_stages[stage_index], c.source,
							VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, raytracing_pipeline_bound, false);
					}
				}
				(void)width;
				(void)height;
				(void)depth;
			}
			break;
		default:
			break;
		}
	}
	return true;
}
