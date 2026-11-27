#include "postprocess.h"

#include "read_auto.h"
#include "read.h"
#include "util_auto.h"
#include "execute_commands.h"
#include <algorithm>
#include <cstring>

#pragma GCC diagnostic ignored "-Wunused-variable"
#if (__clang_major__ > 12) || (!defined(__llvm__) && defined(__GNUC__))
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#endif

static bool setup_execute_commands(lava_file_reader& reader, const trackeddevice& device_data, VkCommandBuffer commandBuffer)
{
	const uint64_t command_buffer_start = gettime();
	assert(reader.parent->simulate);
	assert(!reader.write_output && reader.parent->pass == 0);
	const uint32_t cmdbuffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	command_execution_data data {
		.device_data = device_data,
		.cmdbuffer_data = VkCommandBuffer_index.at(cmdbuffer_index),
		.device_address_remapping = reader.parent->device_address_remapping,
		.global_output_rewrite_queue = reader.parent->global_output_rewrite_queue,
		.pending_descriptor_rewrites = reader.parent->pending_descriptor_rewrites,
		.descriptor_buffer_payloads = reader.parent->descriptor_buffer_payloads,
	};
	const bool r = execute_commands(data);
	const uint64_t command_buffer_time_ns = gettime() - command_buffer_start;
	reader.simulation_command_execution_time_ns += command_buffer_time_ns;
	reader.simulation_shader_setup_time_ns += data.stats.total_shader_setup_time;
	reader.simulation_descriptor_setup_time_ns += data.stats.total_descriptor_setup_time;
	reader.simulation_physical_address_setup_time_ns += data.stats.total_physical_address_setup_time;
	reader.simulation_range_lookup_time_ns += data.stats.total_range_lookup_time;
	reader.simulation_initialization_time_ns += data.stats.total_init_time;
	reader.simulation_run_time_ns += data.stats.total_spirv_run_time;
	reader.simulation_shader_result_time_ns += data.stats.total_shader_result_time;
	if (data.stats.execution_commands > 0 && command_buffer_time_ns > 0)
	{
		DLOG("Simulator execution of cmd_buffer=%u frame=%u packet=%u thread=%u simulator_time=%.2fms commands=%d execution_commands=%d slowest_shader=%d slowest_type=%s slowest_time=%.2fms", (unsigned)cmdbuffer_index,
		     (unsigned)reader.current.frame, (unsigned)reader.current.packet, (unsigned)reader.current.thread, ns_to_ms(command_buffer_time_ns), data.stats.commands,
		     data.stats.execution_commands, (int)data.stats.slowest.shader_module_index, shader_stage_name(data.stats.slowest.stage), ns_to_ms(data.stats.slowest.run_time_ns));
	}
	return r;
}

void postprocess_vkBeginCommandBuffer(callback_context& cb, VkCommandBuffer commandBuffer, const VkCommandBufferBeginInfo* pBeginInfo)
{
	(void)pBeginInfo;
	if (cb.result.vkresult != VK_SUCCESS) return;
	const uint32_t command_buffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	clear_simulator_commands(VkCommandBuffer_index.at(command_buffer_index));
}

void postprocess_vkResetCommandBuffer(callback_context& cb, VkCommandBuffer commandBuffer, VkCommandBufferResetFlags flags)
{
	(void)flags;
	if (cb.result.vkresult != VK_SUCCESS) return;
	const uint32_t command_buffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	clear_simulator_commands(VkCommandBuffer_index.at(command_buffer_index));
}

void postprocess_vkCmdExecuteCommands(callback_context& cb, VkCommandBuffer commandBuffer, uint32_t commandBufferCount,
	const VkCommandBuffer* pCommandBuffers)
{
	const uint32_t command_buffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	trackedcmdbuffer& command_buffer_data = VkCommandBuffer_index.at(command_buffer_index);
	trackedcommand cmd { VKCMDEXECUTECOMMANDS };
	cmd.source = cb.reader.current;
	cmd.data.execute_commands.commandBufferCount = commandBufferCount;
	cmd.data.execute_commands.command_buffer_indices = nullptr;
	if (commandBufferCount > 0)
	{
		cmd.data.execute_commands.command_buffer_indices = static_cast<uint32_t*>(malloc(commandBufferCount * sizeof(uint32_t)));
		assert(cmd.data.execute_commands.command_buffer_indices);
		for (uint32_t i = 0; i < commandBufferCount; i++)
		{
			cmd.data.execute_commands.command_buffer_indices[i] = index_to_VkCommandBuffer.index(pCommandBuffers[i]);
		}
	}
	command_buffer_data.commands.push_back(cmd);
}

static void handle_VkWriteDescriptorSets(uint32_t descriptorWriteCount, const VkWriteDescriptorSet* pDescriptorWrites, bool clear)
{
	(void)clear;
	for (unsigned i = 0; i < descriptorWriteCount; i++)
	{
		const VkDescriptorType type = pDescriptorWrites[i].descriptorType;
		const uint32_t descriptorset_index = index_to_VkDescriptorSet.index(pDescriptorWrites[i].dstSet);
		auto& tds = VkDescriptorSet_index.at(descriptorset_index);
		const uint32_t binding = pDescriptorWrites[i].dstBinding;

		switch (type)
		{
		case VK_DESCRIPTOR_TYPE_SAMPLER:
		case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
		case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
		case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
		case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
			for (unsigned j = 0; j < pDescriptorWrites[i].descriptorCount; j++)
			{
				const uint64_t slot = descriptor_binding_slot(binding, pDescriptorWrites[i].dstArrayElement + j);
				const VkDescriptorImageInfo& info = pDescriptorWrites[i].pImageInfo[j];
				if (info.imageView == VK_NULL_HANDLE && info.sampler == VK_NULL_HANDLE)
				{
					tds.bound_images.erase(slot);
					tds.bound_opaque_descriptors.erase(slot);
					continue;
				}
				image_access access { nullptr, info.imageLayout };
				if (info.imageView != VK_NULL_HANDLE)
				{
					const uint32_t view_index = index_to_VkImageView.index(info.imageView);
					auto& view_data = VkImageView_index.at(view_index);
					auto& image_data = VkImage_index.at(view_data.image_index);
					access.image_data = &image_data;
				}
				tds.bound_images[slot] = access;
				tds.bound_opaque_descriptors.erase(slot);
			}
			break;
		case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
		case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
			for (unsigned j = 0; j < pDescriptorWrites[i].descriptorCount; j++)
			{
				const uint64_t slot = descriptor_binding_slot(binding, pDescriptorWrites[i].dstArrayElement + j);
				if (pDescriptorWrites[i].pBufferInfo[j].buffer == VK_NULL_HANDLE)
				{
					tds.bound_buffers.erase(slot);
					continue;
				}
				const uint32_t buffer_index = index_to_VkBuffer.index(pDescriptorWrites[i].pBufferInfo[j].buffer);
				auto& buffer_data = VkBuffer_index.at(buffer_index);
				VkDeviceSize size = pDescriptorWrites[i].pBufferInfo[j].range;
				if (size == VK_WHOLE_SIZE) size = buffer_data.size - pDescriptorWrites[i].pBufferInfo[j].offset;
				tds.bound_buffers[slot] = buffer_access { &buffer_data, pDescriptorWrites[i].pBufferInfo[j].offset, size };
			}
			break;
		case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
		case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
			for (unsigned j = 0; j < pDescriptorWrites[i].descriptorCount; j++)
			{
				const uint64_t slot = descriptor_binding_slot(binding, pDescriptorWrites[i].dstArrayElement + j);
				if (pDescriptorWrites[i].pBufferInfo[j].buffer == VK_NULL_HANDLE) tds.dynamic_buffers.erase(slot);
				else tds.dynamic_buffers[slot] = pDescriptorWrites[i].pBufferInfo[j];
			}
			break;
		case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
		case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
			for (unsigned j = 0; j < pDescriptorWrites[i].descriptorCount; j++)
			{
				const uint64_t slot = descriptor_binding_slot(binding, pDescriptorWrites[i].dstArrayElement + j);
				if (pDescriptorWrites[i].pTexelBufferView[j] == VK_NULL_HANDLE)
				{
					tds.bound_buffers.erase(slot);
					continue;
				}
				const uint32_t bufferview_index = index_to_VkBufferView.index(pDescriptorWrites[i].pTexelBufferView[j]);
				auto& bufferview_data = VkBufferView_index.at(bufferview_index);
				auto& buffer_data = VkBuffer_index.at(bufferview_data.buffer_index);
				VkDeviceSize size = bufferview_data.range;
				if (size == VK_WHOLE_SIZE) size = buffer_data.size - bufferview_data.offset;
				tds.bound_buffers[slot] = buffer_access { &buffer_data, bufferview_data.offset, size };
			}
			break;
		case VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK: // Provided by VK_VERSION_1_3
			{
				auto* ptr = (VkWriteDescriptorSetInlineUniformBlock*)find_extension(pDescriptorWrites[i].pNext, VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_INLINE_UNIFORM_BLOCK);
				assert(ptr);
				assert(ptr->sType == VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_INLINE_UNIFORM_BLOCK);
				// TBD
			}
			break;
		case VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR: // Provided by VK_KHR_acceleration_structure
			{
				auto* ptr = (VkWriteDescriptorSetAccelerationStructureKHR *)find_extension(pDescriptorWrites[i].pNext, VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR);
				assert(ptr);
				assert(ptr->sType == VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR);
				assert(ptr->accelerationStructureCount == pDescriptorWrites[i].descriptorCount);
				for (unsigned j = 0; j < ptr->accelerationStructureCount; j++)
				{
					const uint64_t slot = descriptor_binding_slot(binding, pDescriptorWrites[i].dstArrayElement + j);
					if (ptr->pAccelerationStructures[j] == VK_NULL_HANDLE)
					{
						tds.bound_opaque_descriptors.erase(slot);
						continue;
					}
					const uint32_t as_index = index_to_VkAccelerationStructureKHR.index(ptr->pAccelerationStructures[j]);
					auto& as_data = VkAccelerationStructureKHR_index.at(as_index);
					uint64_t opaque_value = as_data.capture_device_address;
					if (opaque_value == 0) opaque_value = (uint64_t)ptr->pAccelerationStructures[j];
					tds.bound_opaque_descriptors[slot] = opaque_value;
				}
			}
			break;
		case VK_DESCRIPTOR_TYPE_MUTABLE_EXT: // Provided by VK_EXT_mutable_descriptor_type
			ABORT("vkUpdateDescriptorSets using VK_EXT_mutable_descriptor_type not yet implemented");
			break;
		case VK_DESCRIPTOR_TYPE_BLOCK_MATCH_IMAGE_QCOM: // Provided by VK_QCOM_image_processing
		case VK_DESCRIPTOR_TYPE_SAMPLE_WEIGHT_IMAGE_QCOM: // Provided by VK_QCOM_image_processing
			ABORT("VK_QCOM_image_processing not supported");
			break;
		case VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_NV: // Provided by VK_NV_ray_tracing
			ABORT("VK_NV_ray_tracing not supported");
			break;
		default:
			break;
		case VK_DESCRIPTOR_TYPE_MAX_ENUM:
			ABORT("Bad descriptor type in vkUpdateDescriptorSets");
			break;
		}
	}
}

static void handle_VkCopyDescriptorSets(uint32_t descriptorCopyCount, const VkCopyDescriptorSet* pDescriptorCopies)
{
	if (descriptorCopyCount == 0 || !pDescriptorCopies) return;

	for (unsigned i = 0; i < descriptorCopyCount; i++)
	{
		const uint32_t src_index = index_to_VkDescriptorSet.index(pDescriptorCopies[i].srcSet);
		auto& src = VkDescriptorSet_index.at(src_index);
		const uint32_t dst_index = index_to_VkDescriptorSet.index(pDescriptorCopies[i].dstSet);
		auto& dst = VkDescriptorSet_index.at(dst_index);
		for (uint32_t j = 0; j < pDescriptorCopies[i].descriptorCount; j++)
		{
			const uint64_t src_slot = descriptor_binding_slot(pDescriptorCopies[i].srcBinding, pDescriptorCopies[i].srcArrayElement + j);
			const uint64_t dst_slot = descriptor_binding_slot(pDescriptorCopies[i].dstBinding, pDescriptorCopies[i].dstArrayElement + j);

			auto src_buffer = src.bound_buffers.find(src_slot);
			if (src_buffer != src.bound_buffers.end()) dst.bound_buffers[dst_slot] = src_buffer->second;
			else dst.bound_buffers.erase(dst_slot);

			auto src_image = src.bound_images.find(src_slot);
			if (src_image != src.bound_images.end()) dst.bound_images[dst_slot] = src_image->second;
			else dst.bound_images.erase(dst_slot);

			auto src_opaque = src.bound_opaque_descriptors.find(src_slot);
			if (src_opaque != src.bound_opaque_descriptors.end()) dst.bound_opaque_descriptors[dst_slot] = src_opaque->second;
			else dst.bound_opaque_descriptors.erase(dst_slot);

			auto src_dynamic = src.dynamic_buffers.find(src_slot);
			if (src_dynamic != src.dynamic_buffers.end()) dst.dynamic_buffers[dst_slot] = src_dynamic->second;
			else dst.dynamic_buffers.erase(dst_slot);
		}
	}
}

static VkWriteDescriptorSet* copy_push_descriptor_writes(uint32_t descriptorWriteCount, const VkWriteDescriptorSet* pDescriptorWrites)
{
	if (descriptorWriteCount == 0) return nullptr;
	VkWriteDescriptorSet* writes = (VkWriteDescriptorSet*)calloc(descriptorWriteCount, sizeof(VkWriteDescriptorSet));
	assert(writes);
	for (uint32_t i = 0; i < descriptorWriteCount; i++)
	{
		writes[i] = pDescriptorWrites[i];
		writes[i].pNext = nullptr;
		writes[i].dstSet = VK_NULL_HANDLE;
		writes[i].pImageInfo = nullptr;
		writes[i].pBufferInfo = nullptr;
		writes[i].pTexelBufferView = nullptr;
		switch (writes[i].descriptorType)
		{
		case VK_DESCRIPTOR_TYPE_SAMPLER:
		case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
		case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
		case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
		case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
			writes[i].pImageInfo = (VkDescriptorImageInfo*)malloc(writes[i].descriptorCount * sizeof(VkDescriptorImageInfo));
			assert(writes[i].pImageInfo);
			memcpy((void*)writes[i].pImageInfo, pDescriptorWrites[i].pImageInfo, writes[i].descriptorCount * sizeof(VkDescriptorImageInfo));
			break;
		case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
		case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
		case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
		case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
			writes[i].pBufferInfo = (VkDescriptorBufferInfo*)malloc(writes[i].descriptorCount * sizeof(VkDescriptorBufferInfo));
			assert(writes[i].pBufferInfo);
			memcpy((void*)writes[i].pBufferInfo, pDescriptorWrites[i].pBufferInfo, writes[i].descriptorCount * sizeof(VkDescriptorBufferInfo));
			break;
		case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
		case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
			writes[i].pTexelBufferView = (VkBufferView*)malloc(writes[i].descriptorCount * sizeof(VkBufferView));
			assert(writes[i].pTexelBufferView);
			memcpy((void*)writes[i].pTexelBufferView, pDescriptorWrites[i].pTexelBufferView, writes[i].descriptorCount * sizeof(VkBufferView));
			break;
		case VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR:
			{
				auto* src = (VkWriteDescriptorSetAccelerationStructureKHR*)find_extension(pDescriptorWrites[i].pNext,
					VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR);
				assert(src);
				assert(src->accelerationStructureCount == writes[i].descriptorCount);
				auto* dst = (VkWriteDescriptorSetAccelerationStructureKHR*)calloc(1, sizeof(VkWriteDescriptorSetAccelerationStructureKHR));
				assert(dst);
				*dst = *src;
				dst->pNext = nullptr;
				dst->pAccelerationStructures = (VkAccelerationStructureKHR*)malloc(
					dst->accelerationStructureCount * sizeof(VkAccelerationStructureKHR));
				assert(dst->pAccelerationStructures);
				memcpy((void*)dst->pAccelerationStructures, src->pAccelerationStructures,
					dst->accelerationStructureCount * sizeof(VkAccelerationStructureKHR));
				writes[i].pNext = dst;
			}
			break;
		default:
			ABORT("Push descriptor type %s is not supported by SPIR-V simulation", VkDescriptorType_to_string(writes[i].descriptorType).c_str());
		}
	}
	return writes;
}

static void append_push_descriptor_command(callback_context& cb, VkCommandBuffer commandBuffer, VkPipelineBindPoint pipelineBindPoint,
	VkPipelineLayout layout, uint32_t set, uint32_t descriptorWriteCount, const VkWriteDescriptorSet* pDescriptorWrites)
{
	const uint32_t cmdbuffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	auto& cmdbuffer_data = VkCommandBuffer_index.at(cmdbuffer_index);
	trackedcommand cmd { VKCMDPUSHDESCRIPTORSETKHR };
	cmd.source = cb.reader.current;
	cmd.data.push_descriptorset.pipelineBindPoint = pipelineBindPoint;
	cmd.data.push_descriptorset.layout = layout;
	cmd.data.push_descriptorset.set = set;
	cmd.data.push_descriptorset.descriptorWriteCount = descriptorWriteCount;
	cmd.data.push_descriptorset.pDescriptorWrites = copy_push_descriptor_writes(descriptorWriteCount, pDescriptorWrites);
	cmdbuffer_data.commands.push_back(cmd);
}

void postprocess_vkCmdPushDescriptorSetKHR(callback_context& cb, VkCommandBuffer commandBuffer, VkPipelineBindPoint pipelineBindPoint, VkPipelineLayout layout, uint32_t set, uint32_t descriptorWriteCount, const VkWriteDescriptorSet* pDescriptorWrites)
{
	append_push_descriptor_command(cb, commandBuffer, pipelineBindPoint, layout, set, descriptorWriteCount, pDescriptorWrites);
}

void postprocess_vkCmdPushDescriptorSet(callback_context& cb, VkCommandBuffer commandBuffer, VkPipelineBindPoint pipelineBindPoint, VkPipelineLayout layout, uint32_t set, uint32_t descriptorWriteCount, const VkWriteDescriptorSet* pDescriptorWrites)
{
	postprocess_vkCmdPushDescriptorSetKHR(cb, commandBuffer, pipelineBindPoint, layout, set, descriptorWriteCount, pDescriptorWrites);
}

void postprocess_vkCmdPushDescriptorSet2KHR(callback_context& cb, VkCommandBuffer commandBuffer, const VkPushDescriptorSetInfoKHR* pPushDescriptorSetInfo)
{
	const VkShaderStageFlags graphics_stages = VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_MESH_BIT_EXT;
	const VkShaderStageFlags supported_stages = graphics_stages | VK_SHADER_STAGE_COMPUTE_BIT;
	assert((pPushDescriptorSetInfo->stageFlags & ~supported_stages) == 0);

	// "If stageFlags specifies a subset of all stages corresponding to one or more pipeline bind points, the binding operation still affects all stages corresponding to
	// the given pipeline bind point(s) as if the equivalent original version of this command had been called with the same parameters. For example, specifying a
	// stageFlags value of VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT is equivalent to calling the original version of this
	// command once with VK_PIPELINE_BIND_POINT_GRAPHICS and once with VK_PIPELINE_BIND_POINT_COMPUTE."

	if (pPushDescriptorSetInfo->stageFlags & graphics_stages)
	{
		append_push_descriptor_command(cb, commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pPushDescriptorSetInfo->layout,
			pPushDescriptorSetInfo->set, pPushDescriptorSetInfo->descriptorWriteCount, pPushDescriptorSetInfo->pDescriptorWrites);
	}
	if (pPushDescriptorSetInfo->stageFlags & VK_SHADER_STAGE_COMPUTE_BIT)
	{
		append_push_descriptor_command(cb, commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pPushDescriptorSetInfo->layout,
			pPushDescriptorSetInfo->set, pPushDescriptorSetInfo->descriptorWriteCount, pPushDescriptorSetInfo->pDescriptorWrites);
	}
}

void postprocess_vkCmdPushDescriptorSet2(callback_context& cb, VkCommandBuffer commandBuffer, const VkPushDescriptorSetInfo* pPushDescriptorSetInfo)
{
	postprocess_vkCmdPushDescriptorSet2KHR(cb, commandBuffer, pPushDescriptorSetInfo);
}

void postprocess_vkUpdateDescriptorSets(callback_context& cb, VkDevice device, uint32_t descriptorWriteCount, const VkWriteDescriptorSet* pDescriptorWrites, uint32_t descriptorCopyCount, const VkCopyDescriptorSet* pDescriptorCopies)
{
	handle_VkWriteDescriptorSets(descriptorWriteCount, pDescriptorWrites, true);
	handle_VkCopyDescriptorSets(descriptorCopyCount, pDescriptorCopies);
}

void postprocess_vkCreateDescriptorSetLayout(callback_context& cb, VkDevice device, const VkDescriptorSetLayoutCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator, VkDescriptorSetLayout* pSetLayout)
{
	(void)device;
	(void)pAllocator;
	if (cb.result.vkresult != VK_SUCCESS || !pCreateInfo || !pSetLayout || *pSetLayout == VK_NULL_HANDLE) return;
	const uint32_t layout_index = index_to_VkDescriptorSetLayout.index(*pSetLayout);
	if (layout_index == CONTAINER_INVALID_INDEX) return;
	auto& layout_data = VkDescriptorSetLayout_index.at(layout_index);
	for (uint32_t i = 0; i < pCreateInfo->bindingCount; i++)
	{
		const VkDescriptorSetLayoutBinding& binding = pCreateInfo->pBindings[i];
		layout_data.binding_types[binding.binding] = binding.descriptorType;
		layout_data.binding_counts[binding.binding] = binding.descriptorCount;
	}
}

void postprocess_vkCreatePipelineLayout(callback_context& cb, VkDevice device, const VkPipelineLayoutCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator, VkPipelineLayout* pPipelineLayout)
{
	(void)device;
	(void)pAllocator;
	if (cb.result.vkresult != VK_SUCCESS || !pCreateInfo || !pPipelineLayout || *pPipelineLayout == VK_NULL_HANDLE) return;
	const uint32_t layout_index = index_to_VkPipelineLayout.index(*pPipelineLayout);
	if (layout_index == CONTAINER_INVALID_INDEX) return;
	auto& layout_data = VkPipelineLayout_index.at(layout_index);
	layout_data.layouts.clear();
	layout_data.layout_indices.clear();
	for (uint32_t i = 0; i < pCreateInfo->setLayoutCount; i++)
	{
		layout_data.layouts.push_back(pCreateInfo->pSetLayouts[i]);
		layout_data.layout_indices.push_back(index_to_VkDescriptorSetLayout.index(pCreateInfo->pSetLayouts[i]));
	}
}

void postprocess_vkGetDescriptorSetLayoutSizeEXT(callback_context& cb, VkDevice device, VkDescriptorSetLayout layout,
	VkDeviceSize* pLayoutSizeInBytes)
{
	(void)cb;
	(void)device;
	if (!pLayoutSizeInBytes || layout == VK_NULL_HANDLE) return;
	const uint32_t layout_index = index_to_VkDescriptorSetLayout.index(layout);
	if (layout_index == CONTAINER_INVALID_INDEX) return;
	VkDescriptorSetLayout_index.at(layout_index).size = *pLayoutSizeInBytes;
}

void postprocess_vkGetDescriptorSetLayoutBindingOffsetEXT(callback_context& cb, VkDevice device, VkDescriptorSetLayout layout,
	uint32_t binding, VkDeviceSize* pOffset)
{
	(void)cb;
	(void)device;
	if (!pOffset || layout == VK_NULL_HANDLE) return;
	const uint32_t layout_index = index_to_VkDescriptorSetLayout.index(layout);
	if (layout_index == CONTAINER_INVALID_INDEX) return;
	auto& layout_data = VkDescriptorSetLayout_index.at(layout_index);
	layout_data.offsets[binding] = *pOffset;
}

void postprocess_vkCmdBindDescriptorBuffersEXT(callback_context& cb, VkCommandBuffer commandBuffer, uint32_t bufferCount,
	const VkDescriptorBufferBindingInfoEXT* pBindingInfos)
{
	const uint32_t cmdbuffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	auto& cmdbuffer_data = VkCommandBuffer_index.at(cmdbuffer_index);
	trackedcommand cmd { VKCMDBINDDESCRIPTORBUFFERSEXT };
	cmd.source = cb.reader.current;
	cmd.data.bind_descriptor_buffers_ext.bufferCount = bufferCount;
	if (bufferCount > 0 && pBindingInfos)
	{
		cmd.data.bind_descriptor_buffers_ext.addresses = (VkDeviceAddress*)malloc(bufferCount * sizeof(VkDeviceAddress));
		cmd.data.bind_descriptor_buffers_ext.usages = (VkBufferUsageFlags*)malloc(bufferCount * sizeof(VkBufferUsageFlags));
		if (!cmd.data.bind_descriptor_buffers_ext.addresses || !cmd.data.bind_descriptor_buffers_ext.usages) ABORT("Failed to allocate descriptor buffer binding command data");
		for (uint32_t i = 0; i < bufferCount; i++)
		{
			cmd.data.bind_descriptor_buffers_ext.addresses[i] = pBindingInfos[i].address;
			cmd.data.bind_descriptor_buffers_ext.usages[i] = pBindingInfos[i].usage;
		}
	}
	else
	{
		cmd.data.bind_descriptor_buffers_ext.addresses = nullptr;
		cmd.data.bind_descriptor_buffers_ext.usages = nullptr;
	}
	cmdbuffer_data.commands.push_back(cmd);
}

void postprocess_vkCmdSetDescriptorBufferOffsetsEXT(callback_context& cb, VkCommandBuffer commandBuffer, VkPipelineBindPoint pipelineBindPoint,
	VkPipelineLayout layout, uint32_t firstSet, uint32_t setCount, const uint32_t* pBufferIndices, const VkDeviceSize* pOffsets)
{
	const uint32_t cmdbuffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	auto& cmdbuffer_data = VkCommandBuffer_index.at(cmdbuffer_index);
	trackedcommand cmd { VKCMDSETDESCRIPTORBUFFEROFFSETSEXT };
	cmd.source = cb.reader.current;
	cmd.data.set_descriptor_buffer_offsets_ext.pipelineBindPoint = pipelineBindPoint;
	cmd.data.set_descriptor_buffer_offsets_ext.layout = layout;
	cmd.data.set_descriptor_buffer_offsets_ext.firstSet = firstSet;
	cmd.data.set_descriptor_buffer_offsets_ext.setCount = setCount;
	if (setCount > 0 && pBufferIndices)
	{
		cmd.data.set_descriptor_buffer_offsets_ext.pBufferIndices = (uint32_t*)malloc(setCount * sizeof(uint32_t));
		if (!cmd.data.set_descriptor_buffer_offsets_ext.pBufferIndices) ABORT("Failed to allocate descriptor buffer index command data");
		memcpy(cmd.data.set_descriptor_buffer_offsets_ext.pBufferIndices, pBufferIndices, setCount * sizeof(uint32_t));
	}
	else cmd.data.set_descriptor_buffer_offsets_ext.pBufferIndices = nullptr;
	if (setCount > 0 && pOffsets)
	{
		cmd.data.set_descriptor_buffer_offsets_ext.pOffsets = (VkDeviceSize*)malloc(setCount * sizeof(VkDeviceSize));
		if (!cmd.data.set_descriptor_buffer_offsets_ext.pOffsets) ABORT("Failed to allocate descriptor buffer offset command data");
		memcpy(cmd.data.set_descriptor_buffer_offsets_ext.pOffsets, pOffsets, setCount * sizeof(VkDeviceSize));
	}
	else cmd.data.set_descriptor_buffer_offsets_ext.pOffsets = nullptr;
	cmdbuffer_data.commands.push_back(cmd);
}

void postprocess_vkCmdSetDescriptorBufferOffsets2EXT(callback_context& cb, VkCommandBuffer commandBuffer,
	const VkSetDescriptorBufferOffsetsInfoEXT* pSetDescriptorBufferOffsetsInfo)
{
	assert(pSetDescriptorBufferOffsetsInfo);
	const VkPipelineBindPoint bind_point = (pSetDescriptorBufferOffsetsInfo->stageFlags & VK_SHADER_STAGE_COMPUTE_BIT)
		? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
	postprocess_vkCmdSetDescriptorBufferOffsetsEXT(cb, commandBuffer, bind_point, pSetDescriptorBufferOffsetsInfo->layout,
		pSetDescriptorBufferOffsetsInfo->firstSet, pSetDescriptorBufferOffsetsInfo->setCount,
		pSetDescriptorBufferOffsetsInfo->pBufferIndices, pSetDescriptorBufferOffsetsInfo->pOffsets);
}

void postprocess_vkCmdBindDescriptorSets(callback_context& cb, VkCommandBuffer commandBuffer, VkPipelineBindPoint pipelineBindPoint, VkPipelineLayout layout,
	uint32_t firstSet, uint32_t descriptorSetCount, const VkDescriptorSet* pDescriptorSets, uint32_t dynamicOffsetCount, const uint32_t* pDynamicOffsets)
{
	const uint32_t cmdbuffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	auto& cmdbuffer_data = VkCommandBuffer_index.at(cmdbuffer_index);
	trackedcommand cmd { VKCMDBINDDESCRIPTORSETS };
	cmd.source = cb.reader.current;
	cmd.data.bind_descriptorsets.pipelineBindPoint = pipelineBindPoint;
	cmd.data.bind_descriptorsets.layout = layout;
	cmd.data.bind_descriptorsets.firstSet = firstSet;
	cmd.data.bind_descriptorsets.descriptorSetCount = descriptorSetCount;
	if (descriptorSetCount > 0)
	{
		cmd.data.bind_descriptorsets.pDescriptorSets = (uint32_t*)malloc(descriptorSetCount * sizeof(uint32_t));
		for (uint32_t i = 0; i < descriptorSetCount; i++)
		{
			const uint32_t descriptorset_index = index_to_VkDescriptorSet.index(pDescriptorSets[i]);
			cmd.data.bind_descriptorsets.pDescriptorSets[i] = descriptorset_index;
		}
	}
	else cmd.data.bind_descriptorsets.pDescriptorSets = nullptr;
	cmd.data.bind_descriptorsets.dynamicOffsetCount = dynamicOffsetCount;
	if (dynamicOffsetCount > 0 && pDynamicOffsets)
	{
		cmd.data.bind_descriptorsets.pDynamicOffsets = (uint32_t*)malloc(dynamicOffsetCount * sizeof(uint32_t));
		memcpy(cmd.data.bind_descriptorsets.pDynamicOffsets, pDynamicOffsets, dynamicOffsetCount * sizeof(uint32_t));
	}
	else cmd.data.bind_descriptorsets.pDynamicOffsets = nullptr;
	cmdbuffer_data.commands.push_back(cmd);
}

void postprocess_vkCmdBindDescriptorSets2KHR(callback_context& cb, VkCommandBuffer commandBuffer, const VkBindDescriptorSetsInfoKHR* pBindDescriptorSetsInfo)
{
	if ((pBindDescriptorSetsInfo->stageFlags & VK_SHADER_STAGE_VERTEX_BIT) || (pBindDescriptorSetsInfo->stageFlags & VK_SHADER_STAGE_FRAGMENT_BIT))
	{
		postprocess_vkCmdBindDescriptorSets(cb, commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pBindDescriptorSetsInfo->layout,
			pBindDescriptorSetsInfo->firstSet, pBindDescriptorSetsInfo->descriptorSetCount, pBindDescriptorSetsInfo->pDescriptorSets,
			pBindDescriptorSetsInfo->dynamicOffsetCount, pBindDescriptorSetsInfo->pDynamicOffsets);
	}
	if (pBindDescriptorSetsInfo->stageFlags & VK_SHADER_STAGE_COMPUTE_BIT)
	{
		postprocess_vkCmdBindDescriptorSets(cb, commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pBindDescriptorSetsInfo->layout,
			pBindDescriptorSetsInfo->firstSet, pBindDescriptorSetsInfo->descriptorSetCount, pBindDescriptorSetsInfo->pDescriptorSets,
			pBindDescriptorSetsInfo->dynamicOffsetCount, pBindDescriptorSetsInfo->pDynamicOffsets);
	}
}

void postprocess_vkCmdBindDescriptorSets2(callback_context& cb, VkCommandBuffer commandBuffer, const VkBindDescriptorSetsInfo* pBindDescriptorSetsInfo)
{
	postprocess_vkCmdBindDescriptorSets2KHR(cb, commandBuffer, pBindDescriptorSetsInfo);
}

void postprocess_vkQueueSubmit2(callback_context& cb, VkQueue queue, uint32_t submitCount, const VkSubmitInfo2* pSubmits, VkFence fence)
{
	if (!cb.reader.parent->simulate) return;
	assert(cb.reader.parent->pass == 0);
	assert(!cb.reader.write_output);
	const uint32_t queue_index = index_to_VkQueue.index(queue);
	auto& queue_data = VkQueue_index.at(queue_index);
	const uint32_t device_index = queue_data.device_index;
	assert(device_index != UINT32_MAX);
	auto& device_data = VkDevice_index.at(device_index);
	for (uint32_t i = 0; i < submitCount; i++)
	{
		for (uint32_t j = 0; j < pSubmits[i].commandBufferInfoCount; j++)
		{
			setup_execute_commands(cb.reader, device_data, pSubmits[i].pCommandBufferInfos[j].commandBuffer);
		}
	}
}

void postprocess_vkQueueSubmit2KHR(callback_context& cb, VkQueue queue, uint32_t submitCount, const VkSubmitInfo2KHR* pSubmits, VkFence fence)
{
	postprocess_vkQueueSubmit2(cb, queue, submitCount, pSubmits, fence);
}

void postprocess_vkQueueSubmit(callback_context& cb, VkQueue queue, uint32_t submitCount, const VkSubmitInfo* pSubmits, VkFence fence)
{
	if (!cb.reader.parent->simulate) return;
	assert(cb.reader.parent->pass == 0);
	assert(!cb.reader.write_output);
	const uint32_t queue_index = index_to_VkQueue.index(queue);
	auto& queue_data = VkQueue_index.at(queue_index);
	const uint32_t device_index = queue_data.device_index;
	assert(device_index != UINT32_MAX);
	auto& device_data = VkDevice_index.at(device_index);
	for (uint32_t i = 0; i < submitCount; i++)
	{
		for (uint32_t j = 0; j < pSubmits[i].commandBufferCount; j++)
		{
			setup_execute_commands(cb.reader, device_data, pSubmits[i].pCommandBuffers[j]);
		}
	}
}

void postprocess_vkCmdBindPipeline(callback_context& cb, VkCommandBuffer commandBuffer, VkPipelineBindPoint pipelineBindPoint, VkPipeline pipeline)
{
	const uint32_t cmdbuffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	const uint32_t pipeline_index = index_to_VkPipeline.index(pipeline);
	auto& cmdbuffer_data = VkCommandBuffer_index.at(cmdbuffer_index);
	trackedcommand cmd { VKCMDBINDPIPELINE };
	cmd.source = cb.reader.current;
	cmd.data.bind_pipeline.pipelineBindPoint = pipelineBindPoint;
	cmd.data.bind_pipeline.pipeline_index = pipeline_index;
	cmdbuffer_data.commands.push_back(cmd);
}

static void init_acceleration_structure_instance_uses(trackedcommand& cmd)
{
	cmd.data.build_acceleration_structures.instance_count = 0;
	cmd.data.build_acceleration_structures.instance_addresses = nullptr;
	cmd.data.build_acceleration_structures.primitive_offsets = nullptr;
	cmd.data.build_acceleration_structures.primitive_counts = nullptr;
	cmd.data.build_acceleration_structures.indirect_range_addresses = nullptr;
}

static void free_acceleration_structure_instance_uses(trackedcommand& cmd)
{
	free(cmd.data.build_acceleration_structures.instance_addresses);
	free(cmd.data.build_acceleration_structures.primitive_offsets);
	free(cmd.data.build_acceleration_structures.primitive_counts);
	free(cmd.data.build_acceleration_structures.indirect_range_addresses);
	cmd.data.build_acceleration_structures.instance_addresses = nullptr;
	cmd.data.build_acceleration_structures.primitive_offsets = nullptr;
	cmd.data.build_acceleration_structures.primitive_counts = nullptr;
	cmd.data.build_acceleration_structures.indirect_range_addresses = nullptr;
	cmd.data.build_acceleration_structures.instance_count = 0;
}

static void append_acceleration_structure_instance_use(trackedcommand& cmd, VkDeviceAddress address, VkDeviceSize primitive_offset, uint32_t primitive_count,
	VkDeviceAddress indirect_range_address = 0)
{
	if (address == 0 || (primitive_count == 0 && indirect_range_address == 0)) return;
	const uint32_t index = cmd.data.build_acceleration_structures.instance_count;
	const uint32_t count = index + 1;
	VkDeviceAddress* addresses = (VkDeviceAddress*)malloc(count * sizeof(VkDeviceAddress));
	VkDeviceSize* offsets = (VkDeviceSize*)malloc(count * sizeof(VkDeviceSize));
	uint32_t* counts = (uint32_t*)malloc(count * sizeof(uint32_t));
	VkDeviceAddress* indirect_ranges = (VkDeviceAddress*)malloc(count * sizeof(VkDeviceAddress));
	if (!addresses || !offsets || !counts || !indirect_ranges)
	{
		free(addresses);
		free(offsets);
		free(counts);
		free(indirect_ranges);
		ABORT("Failed to allocate acceleration structure instance tracking");
	}
	if (index > 0)
	{
		memcpy(addresses, cmd.data.build_acceleration_structures.instance_addresses, index * sizeof(VkDeviceAddress));
		memcpy(offsets, cmd.data.build_acceleration_structures.primitive_offsets, index * sizeof(VkDeviceSize));
		memcpy(counts, cmd.data.build_acceleration_structures.primitive_counts, index * sizeof(uint32_t));
		memcpy(indirect_ranges, cmd.data.build_acceleration_structures.indirect_range_addresses, index * sizeof(VkDeviceAddress));
	}
	free(cmd.data.build_acceleration_structures.instance_addresses);
	free(cmd.data.build_acceleration_structures.primitive_offsets);
	free(cmd.data.build_acceleration_structures.primitive_counts);
	free(cmd.data.build_acceleration_structures.indirect_range_addresses);
	addresses[index] = address;
	offsets[index] = primitive_offset;
	counts[index] = primitive_count;
	indirect_ranges[index] = indirect_range_address;
	cmd.data.build_acceleration_structures.instance_count = count;
	cmd.data.build_acceleration_structures.instance_addresses = addresses;
	cmd.data.build_acceleration_structures.primitive_offsets = offsets;
	cmd.data.build_acceleration_structures.primitive_counts = counts;
	cmd.data.build_acceleration_structures.indirect_range_addresses = indirect_ranges;
}

void postprocess_vkCmdBuildAccelerationStructuresKHR(callback_context& cb, VkCommandBuffer commandBuffer, uint32_t infoCount,
	const VkAccelerationStructureBuildGeometryInfoKHR* pInfos, const VkAccelerationStructureBuildRangeInfoKHR* const* ppBuildRangeInfos)
{
	if (!pInfos || !ppBuildRangeInfos || infoCount == 0) return;
	const uint32_t cmdbuffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	auto& cmdbuffer_data = VkCommandBuffer_index.at(cmdbuffer_index);
	trackedcommand cmd { VKCMDBUILDACCELERATIONSTRUCTURESKHR };
	cmd.source = cb.reader.current;
	init_acceleration_structure_instance_uses(cmd);

	for (uint32_t info_idx = 0; info_idx < infoCount; info_idx++)
	{
		const VkAccelerationStructureBuildGeometryInfoKHR& info = pInfos[info_idx];
		const VkAccelerationStructureBuildRangeInfoKHR* ranges = ppBuildRangeInfos[info_idx];
		if (!ranges) continue;
		for (uint32_t g = 0; g < info.geometryCount; g++)
		{
			const VkAccelerationStructureGeometryKHR* geometry = nullptr;
			if (info.pGeometries) geometry = &info.pGeometries[g];
			else if (info.ppGeometries) geometry = info.ppGeometries[g];
			if (!geometry || geometry->geometryType != VK_GEOMETRY_TYPE_INSTANCES_KHR) continue;

			const VkAccelerationStructureGeometryInstancesDataKHR& instances = geometry->geometry.instances;
			if (instances.arrayOfPointers)
			{
				ABORT("vkCmdBuildAccelerationStructuresKHR postprocess does not support arrayOfPointers");
			}
			append_acceleration_structure_instance_use(cmd, instances.data.deviceAddress, ranges[g].primitiveOffset, ranges[g].primitiveCount);
		}
	}

	if (cmd.data.build_acceleration_structures.instance_count == 0)
	{
		free_acceleration_structure_instance_uses(cmd);
		return;
	}
	cmdbuffer_data.commands.push_back(cmd);
}

void postprocess_vkCmdBuildAccelerationStructuresIndirectKHR(callback_context& cb, VkCommandBuffer commandBuffer, uint32_t infoCount,
	const VkAccelerationStructureBuildGeometryInfoKHR* pInfos, const VkDeviceAddress* pIndirectDeviceAddresses,
	const uint32_t* pIndirectStrides, const uint32_t* const* ppMaxPrimitiveCounts)
{
	(void)ppMaxPrimitiveCounts;
	if (!pInfos || !pIndirectDeviceAddresses || !pIndirectStrides || infoCount == 0) return;
	const uint32_t cmdbuffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	auto& cmdbuffer_data = VkCommandBuffer_index.at(cmdbuffer_index);
	trackedcommand cmd { VKCMDBUILDACCELERATIONSTRUCTURESKHR };
	cmd.source = cb.reader.current;
	init_acceleration_structure_instance_uses(cmd);

	for (uint32_t info_idx = 0; info_idx < infoCount; info_idx++)
	{
		const VkAccelerationStructureBuildGeometryInfoKHR& info = pInfos[info_idx];
		const VkDeviceAddress ranges_address = pIndirectDeviceAddresses[info_idx];
		if (ranges_address == 0) continue;
		const uint32_t stride = pIndirectStrides[info_idx];
		for (uint32_t g = 0; g < info.geometryCount; g++)
		{
			const VkAccelerationStructureGeometryKHR* geometry = nullptr;
			if (info.pGeometries) geometry = &info.pGeometries[g];
			else if (info.ppGeometries) geometry = info.ppGeometries[g];
			if (!geometry || geometry->geometryType != VK_GEOMETRY_TYPE_INSTANCES_KHR) continue;

			const VkAccelerationStructureGeometryInstancesDataKHR& instances = geometry->geometry.instances;
			if (instances.arrayOfPointers)
			{
				ABORT("vkCmdBuildAccelerationStructuresIndirectKHR postprocess does not support arrayOfPointers");
			}
			if (stride < sizeof(VkAccelerationStructureBuildRangeInfoKHR))
			{
				ABORT("vkCmdBuildAccelerationStructuresIndirectKHR postprocess got invalid indirect stride %u for build info %u",
					(unsigned)stride, (unsigned)info_idx);
			}
			const VkDeviceAddress range_address = ranges_address + (VkDeviceAddress)g * stride;
			if (range_address < ranges_address)
			{
				ABORT("vkCmdBuildAccelerationStructuresIndirectKHR indirect range address overflow for build info %u",
					(unsigned)info_idx);
			}
			append_acceleration_structure_instance_use(cmd, instances.data.deviceAddress, 0, 0, range_address);
		}
	}

	if (cmd.data.build_acceleration_structures.instance_count == 0)
	{
		free_acceleration_structure_instance_uses(cmd);
		return;
	}
	cmdbuffer_data.commands.push_back(cmd);
}

void postprocess_draw_command(callback_context& cb, uint32_t commandbuffer_index, trackedcmdbuffer& commandbuffer_data)
{
	lava::lock_guard lock(sync_mutex);
	trackedcommand cmd { VKCMDDRAW };
	cmd.source = cb.reader.current;
	commandbuffer_data.commands.push_back(cmd);
}

void postprocess_raytracing_command(callback_context& cb, uint32_t commandbuffer_index, trackedcmdbuffer& commandbuffer_data)
{
	lava::lock_guard lock(sync_mutex);
	if (commandbuffer_data.pending_raytracing_marker)
	{
		commandbuffer_data.pending_raytracing_marker = false;
		return;
	}
	trackedcommand cmd { VKCMDTRACERAYSKHR };
	cmd.source = cb.reader.current;
	cmd.trace_rays_valid = false;
	commandbuffer_data.commands.push_back(cmd);
}

void postprocess_compute_command(callback_context& cb, uint32_t commandbuffer_index, trackedcmdbuffer& commandbuffer_data, const trackedcommand::compute_dispatch& dispatch)
{
	lava::lock_guard lock(sync_mutex);
	if (!commandbuffer_data.commands.empty())
	{
		const auto& last = commandbuffer_data.commands.back();
		if (last.id == VKCMDDISPATCHDATAGRAPHARM &&
			last.source.packet == cb.reader.current.packet &&
			last.source.frame == cb.reader.current.frame &&
			last.source.thread == cb.reader.current.thread &&
			last.source.call_id == cb.reader.current.call_id)
		{
			return;
		}
	}
	trackedcommand cmd { VKCMDDISPATCH };
	cmd.source = cb.reader.current;
	cmd.dispatch = dispatch;
	commandbuffer_data.commands.push_back(cmd);
}

void postprocess_vkCmdUpdateBuffer(callback_context& cb, VkCommandBuffer commandBuffer, VkBuffer dstBuffer, VkDeviceSize dstOffset, VkDeviceSize dataSize, const void* pData)
{
	uint32_t cmdbuffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	auto& cmdbuffer_data = VkCommandBuffer_index.at(cmdbuffer_index);
	trackedcommand cmd { VKCMDUPDATEBUFFER };
	cmd.source = cb.reader.current;
	cmd.data.update_buffer.size = dataSize;
	cmd.data.update_buffer.offset = dstOffset;
	cmd.data.update_buffer.buffer_index = index_to_VkBuffer.index(dstBuffer);
	cmd.data.update_buffer.values = (char*)malloc(dataSize);
	memcpy(cmd.data.update_buffer.values, pData, dataSize);
	cmdbuffer_data.commands.push_back(cmd);
}

void postprocess_vkCmdFillBuffer(callback_context& cb, VkCommandBuffer commandBuffer, VkBuffer dstBuffer, VkDeviceSize dstOffset, VkDeviceSize size, uint32_t value)
{
	const uint32_t cmdbuffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	auto& cmdbuffer_data = VkCommandBuffer_index.at(cmdbuffer_index);
	trackedcommand cmd { VKCMDFILLBUFFER };
	cmd.source = cb.reader.current;
	cmd.data.fill_buffer.offset = dstOffset;
	cmd.data.fill_buffer.size = size;
	cmd.data.fill_buffer.buffer_index = index_to_VkBuffer.index(dstBuffer);
	cmd.data.fill_buffer.value = value;
	cmdbuffer_data.commands.push_back(cmd);
}

static void postprocess_copy_buffer(callback_context& cb, VkCommandBuffer commandBuffer, VkBuffer srcBuffer, VkBuffer dstBuffer, uint32_t regionCount)
{
	uint32_t cmdbuffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	auto& cmdbuffer_data = VkCommandBuffer_index.at(cmdbuffer_index);
	trackedcommand cmd { VKCMDCOPYBUFFER };
	cmd.source = cb.reader.current;
	cmd.data.copy_buffer.src_buffer_index = index_to_VkBuffer.index(srcBuffer);
	cmd.data.copy_buffer.dst_buffer_index = index_to_VkBuffer.index(dstBuffer);
	cmd.data.copy_buffer.regionCount = regionCount;
	cmd.data.copy_buffer.pRegions = regionCount ? (VkBufferCopy*)malloc(regionCount * sizeof(VkBufferCopy)) : nullptr;
	cmdbuffer_data.commands.push_back(cmd);
}

static void postprocess_copy_buffer_relationship_locked(VkBuffer srcBuffer, VkBuffer dstBuffer)
{
	const uint32_t src_index = index_to_VkBuffer.index(srcBuffer);
	const uint32_t dst_index = index_to_VkBuffer.index(dstBuffer);
	if (src_index == CONTAINER_INVALID_INDEX || dst_index == CONTAINER_INVALID_INDEX ||
	    src_index >= VkBuffer_index.size() || dst_index >= VkBuffer_index.size()) return;

	auto& copied = VkBuffer_index.at(src_index).copied_to_buffers;
	if (std::find(copied.begin(), copied.end(), dst_index) == copied.end())
	{
		copied.push_back(dst_index);
	}
}

static void postprocess_copy_buffer_relationship(callback_context& cb, VkBuffer srcBuffer, VkBuffer dstBuffer)
{
	if (cb.reader.parent->simulate)
	{
		postprocess_copy_buffer_relationship_locked(srcBuffer, dstBuffer);
		return;
	}

	lava::lock_guard lock(sync_mutex);
	postprocess_copy_buffer_relationship_locked(srcBuffer, dstBuffer);
}

void postprocess_vkCmdCopyBuffer(callback_context& cb, VkCommandBuffer commandBuffer, VkBuffer srcBuffer, VkBuffer dstBuffer, uint32_t regionCount, const VkBufferCopy* pRegions)
{
	postprocess_copy_buffer(cb, commandBuffer, srcBuffer, dstBuffer, regionCount);
	if (regionCount) memcpy(VkCommandBuffer_index.at(index_to_VkCommandBuffer.index(commandBuffer)).commands.back().data.copy_buffer.pRegions, pRegions, regionCount * sizeof(VkBufferCopy));
	postprocess_copy_buffer_relationship(cb, srcBuffer, dstBuffer);
}

void postprocess_vkCmdCopyBuffer2(callback_context& cb, VkCommandBuffer commandBuffer, const VkCopyBufferInfo2* pCopyBufferInfo)
{
	if (!pCopyBufferInfo) return;
	postprocess_copy_buffer(cb, commandBuffer, pCopyBufferInfo->srcBuffer, pCopyBufferInfo->dstBuffer, pCopyBufferInfo->regionCount);
	VkBufferCopy* pRegions = VkCommandBuffer_index.at(index_to_VkCommandBuffer.index(commandBuffer)).commands.back().data.copy_buffer.pRegions;
	for (uint32_t i = 0; i < pCopyBufferInfo->regionCount; i++)
	{
		pRegions[i].srcOffset = pCopyBufferInfo->pRegions[i].srcOffset;
		pRegions[i].dstOffset = pCopyBufferInfo->pRegions[i].dstOffset;
		pRegions[i].size = pCopyBufferInfo->pRegions[i].size;
	}
	postprocess_copy_buffer_relationship(cb, pCopyBufferInfo->srcBuffer, pCopyBufferInfo->dstBuffer);
}

void postprocess_vkCmdCopyBuffer2KHR(callback_context& cb, VkCommandBuffer commandBuffer, const VkCopyBufferInfo2* pCopyBufferInfo)
{
	postprocess_vkCmdCopyBuffer2(cb, commandBuffer, pCopyBufferInfo);
}

static void postprocess_buffer_to_image_locked(VkBuffer srcBuffer, VkImage dstImage)
{
	const uint32_t buffer_index = index_to_VkBuffer.index(srcBuffer);
	if (buffer_index == CONTAINER_INVALID_INDEX || buffer_index >= VkBuffer_index.size()) return;

	auto& buffer_data = VkBuffer_index.at(buffer_index);
	buffer_data.is_image_source = true;
	const uint32_t image_index = index_to_VkImage.index(dstImage);
	if (image_index == CONTAINER_INVALID_INDEX || image_index >= VkImage_index.size()) return;
	const VkFormat format = VkImage_index.at(image_index).format;
	if (std::find(buffer_data.image_source_formats.begin(), buffer_data.image_source_formats.end(), format) == buffer_data.image_source_formats.end())
	{
		buffer_data.image_source_formats.push_back(format);
	}
}

static void postprocess_buffer_to_image(callback_context& cb, VkBuffer srcBuffer, VkImage dstImage)
{
	if (cb.reader.parent->simulate)
	{
		postprocess_buffer_to_image_locked(srcBuffer, dstImage);
		return;
	}

	lava::lock_guard lock(sync_mutex);
	postprocess_buffer_to_image_locked(srcBuffer, dstImage);
}

void postprocess_vkCmdCopyBufferToImage(callback_context& cb, VkCommandBuffer commandBuffer, VkBuffer srcBuffer, VkImage dstImage, VkImageLayout dstImageLayout, uint32_t regionCount, const VkBufferImageCopy* pRegions)
{
	(void)commandBuffer;
	(void)dstImageLayout;
	(void)regionCount;
	(void)pRegions;
	postprocess_buffer_to_image(cb, srcBuffer, dstImage);
}

void postprocess_vkCmdCopyBufferToImage2(callback_context& cb, VkCommandBuffer commandBuffer, const VkCopyBufferToImageInfo2* pCopyBufferInfo)
{
	(void)commandBuffer;
	if (pCopyBufferInfo && pCopyBufferInfo->srcBuffer != VK_NULL_HANDLE)
	{
		postprocess_buffer_to_image(cb, pCopyBufferInfo->srcBuffer, pCopyBufferInfo->dstImage);
	}
}

void postprocess_vkCmdCopyBufferToImage2KHR(callback_context& cb, VkCommandBuffer commandBuffer, const VkCopyBufferToImageInfo2* pCopyBufferInfo)
{
	postprocess_vkCmdCopyBufferToImage2(cb, commandBuffer, pCopyBufferInfo);
}

static void postprocess_push_constants(callback_context& cb, VkCommandBuffer commandBuffer, uint32_t offset, uint32_t size, const void* pValues)
{
	uint32_t cmdbuffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	auto& cmdbuffer_data = VkCommandBuffer_index.at(cmdbuffer_index);
	trackedcommand cmd { VKCMDPUSHCONSTANTS };
	cmd.source = cb.reader.current;
	cmd.data.push_constants.offset = offset;
	cmd.data.push_constants.size = size;
	cmd.data.push_constants.values = (char*)malloc(size);
	memcpy(cmd.data.push_constants.values, pValues, size);
	cmdbuffer_data.commands.push_back(cmd);
}

void postprocess_vkCmdPushConstants(callback_context& cb, VkCommandBuffer commandBuffer, VkPipelineLayout layout, VkShaderStageFlags stageFlags, uint32_t offset, uint32_t size, const void* pValues)
{
	postprocess_push_constants(cb, commandBuffer, offset, size, pValues);
}

void postprocess_vkCmdPushConstants2KHR(callback_context& cb, VkCommandBuffer commandBuffer, const VkPushConstantsInfoKHR* pPushConstantsInfo)
{
	postprocess_push_constants(cb, commandBuffer, pPushConstantsInfo->offset, pPushConstantsInfo->size, pPushConstantsInfo->pValues);
}

void postprocess_vkCmdPushConstants2(callback_context& cb, VkCommandBuffer commandBuffer, const VkPushConstantsInfo* pPushConstantsInfo)
{
	postprocess_vkCmdPushConstants2KHR(cb, commandBuffer, pPushConstantsInfo);
}

static void copy_shader_stage(const trackedpipeline& pipeline_data, shader_stage& stage, const VkPipelineShaderStageCreateInfo& info,
	const change_source& source)
{
	stage.device_index = pipeline_data.device_index;
	stage.flags = info.flags;
	stage.module = info.module;
	if (stage.module == VK_NULL_HANDLE) // allowed since maintenance 5
	{
		auto* idext = (VkPipelineShaderStageModuleIdentifierCreateInfoEXT*)find_extension(info.pNext, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT);
		assert(!idext); // not yet supported
		auto* smciext = (VkShaderModuleCreateInfo*)find_extension(info.pNext, VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
		assert(smciext); // must have this if no module is defined!
		if (smciext)
		{
			stage.code.resize(smciext->codeSize / sizeof(uint32_t));
			memcpy(stage.code.data(), smciext->pCode, smciext->codeSize);
			stage.enables_device_address = shader_has_device_addresses(stage.code);
		}
	}
	else // old style shader modules
	{
		const uint32_t shader_index = index_to_VkShaderModule.index(stage.module);
		const auto& shader_data = VkShaderModule_index.at(shader_index);
		stage.code = shader_data.code;
		stage.shader_module_index = shader_index;
		stage.enables_device_address = shader_data.enables_device_address || shader_has_device_addresses(stage.code);
	}
	stage.name = info.pName;
	stage.stage = info.stage;
	stage.unique_index = (uint64_t)pipeline_data.index | ((uint64_t)info.stage << 32);
	if (info.pSpecializationInfo)
	{
		stage.specialization_constants.resize(info.pSpecializationInfo->mapEntryCount);
		memcpy(stage.specialization_constants.data(), info.pSpecializationInfo->pMapEntries,
			info.pSpecializationInfo->mapEntryCount * sizeof(VkSpecializationMapEntry));
		stage.specialization_data.resize(info.pSpecializationInfo->dataSize);
		memcpy(stage.specialization_data.data(), info.pSpecializationInfo->pData, info.pSpecializationInfo->dataSize);
		stage.specialization_sources.register_source(0, info.pSpecializationInfo->dataSize, source);
		stage.specialization_sources_valid = info.pSpecializationInfo->dataSize > 0;
		stage.specialization_source_object_type = VK_OBJECT_TYPE_PIPELINE;
		stage.specialization_source_object_index = pipeline_data.index;
		stage.specialization_source_stage_index = stage.index;
	}
	stage.self_test();
}

static const VkDataGraphPipelineShaderModuleCreateInfoARM* find_data_graph_shader_module_create_info(const VkDataGraphPipelineCreateInfoARM& info)
{
	return (const VkDataGraphPipelineShaderModuleCreateInfoARM*)find_extension(&info, VK_STRUCTURE_TYPE_DATA_GRAPH_PIPELINE_SHADER_MODULE_CREATE_INFO_ARM);
}

static void copy_data_graph_shader_stage(const trackedpipeline& pipeline_data, shader_stage& stage, const VkDataGraphPipelineShaderModuleCreateInfoARM& info,
	const change_source& source)
{
	(void)source;
	stage.device_index = pipeline_data.device_index;
	stage.flags = (VkPipelineShaderStageCreateFlags)0;
	stage.module = info.module;
	if (stage.module == VK_NULL_HANDLE)
	{
		auto* smciext = (const VkShaderModuleCreateInfo*)find_extension(info.pNext, VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
		assert(smciext); // must have this if no module is defined
		if (smciext)
		{
			stage.code.resize(smciext->codeSize / sizeof(uint32_t));
			memcpy(stage.code.data(), smciext->pCode, smciext->codeSize);
			stage.enables_device_address = shader_has_device_addresses(stage.code);
		}
	}
	else
	{
		const uint32_t shader_index = index_to_VkShaderModule.index(stage.module);
		const auto& shader_data = VkShaderModule_index.at(shader_index);
		stage.code = shader_data.code;
		stage.shader_module_index = shader_index;
		stage.enables_device_address = shader_data.enables_device_address || shader_has_device_addresses(stage.code);
	}
	stage.name = info.pName ? info.pName : "";
	stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; // Reuse the existing single-stage metadata path until GraphARM execution is modeled separately.
	stage.unique_index = (uint64_t)pipeline_data.index | ((uint64_t)VK_PIPELINE_BIND_POINT_DATA_GRAPH_ARM << 32);
	if (info.pSpecializationInfo)
	{
		stage.specialization_constants.resize(info.pSpecializationInfo->mapEntryCount);
		memcpy(stage.specialization_constants.data(), info.pSpecializationInfo->pMapEntries,
			info.pSpecializationInfo->mapEntryCount * sizeof(VkSpecializationMapEntry));
		stage.specialization_data.resize(info.pSpecializationInfo->dataSize);
		memcpy(stage.specialization_data.data(), info.pSpecializationInfo->pData, info.pSpecializationInfo->dataSize);
	}
	stage.self_test();
}

void postprocess_vkCreateDataGraphPipelineSessionARM(callback_context& cb, VkDevice device,
	const VkDataGraphPipelineSessionCreateInfoARM* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkDataGraphPipelineSessionARM* pSession)
{
	(void)cb;
	(void)pAllocator;
	if (!pCreateInfo || !pSession || *pSession == VK_NULL_HANDLE) return;
	const uint32_t session_index = index_to_VkDataGraphPipelineSessionARM.index(*pSession);
	if (session_index == CONTAINER_INVALID_INDEX) return;
	auto& session_data = VkDataGraphPipelineSessionARM_index.at(session_index);
	session_data.parent_device_index = index_to_VkDevice.index(device);
	session_data.object_type = VK_OBJECT_TYPE_DATA_GRAPH_PIPELINE_SESSION_ARM;
	session_data.flags = pCreateInfo->flags;
	session_data.pipeline_index = index_to_VkPipeline.index(pCreateInfo->dataGraphPipeline);
	session_data.self_test();
}

void postprocess_vkGetDataGraphPipelineSessionMemoryRequirementsARM(callback_context& cb, VkDevice device,
	const VkDataGraphPipelineSessionMemoryRequirementsInfoARM* pInfo, VkMemoryRequirements2* pMemoryRequirements)
{
	(void)cb;
	(void)device;
	if (!pInfo || !pMemoryRequirements || pInfo->session == VK_NULL_HANDLE) return;
	const uint32_t session_index = index_to_VkDataGraphPipelineSessionARM.index(pInfo->session);
	if (session_index == CONTAINER_INVALID_INDEX) return;
	auto& session_data = VkDataGraphPipelineSessionARM_index.at(session_index);
	auto& binding = session_data.get_binding(pInfo->bindPoint, pInfo->objectIndex);
	copy_recorded_memory_requirements(binding.reqs, pMemoryRequirements);
}

void postprocess_vkBindDataGraphPipelineSessionMemoryARM(callback_context& cb, VkDevice device, uint32_t bindInfoCount,
	const VkBindDataGraphPipelineSessionMemoryInfoARM* pBindInfos)
{
	(void)cb;
	(void)device;
	if (!pBindInfos) return;
	for (uint32_t i = 0; i < bindInfoCount; i++)
	{
		if (pBindInfos[i].session == VK_NULL_HANDLE) continue;
		const uint32_t session_index = index_to_VkDataGraphPipelineSessionARM.index(pBindInfos[i].session);
		if (session_index == CONTAINER_INVALID_INDEX) continue;
		auto& session_data = VkDataGraphPipelineSessionARM_index.at(session_index);
		auto& binding = session_data.get_binding(pBindInfos[i].bindPoint, pBindInfos[i].objectIndex);
		binding.backing = pBindInfos[i].memory;
		binding.offset = pBindInfos[i].memoryOffset;
	}
}

void postprocess_vkCreateComputePipelines(callback_context& cb, VkDevice device, VkPipelineCache pipelineCache, uint32_t createInfoCount,
	const VkComputePipelineCreateInfo* pCreateInfos, const VkAllocationCallbacks* pAllocator, VkPipeline* pPipelines)
{
	for (uint32_t i = 0; i < createInfoCount; i++)
	{
		const uint32_t pipeline_index = index_to_VkPipeline.index(pPipelines[i]);
		trackedpipeline& pipeline_data = VkPipeline_index.at(pipeline_index);
		pipeline_data.shader_stages.resize(1);
		pipeline_data.shader_stages[0].index = 0;
		copy_shader_stage(pipeline_data, pipeline_data.shader_stages[0], pCreateInfos[i].stage, cb.reader.current);
	}
}

void postprocess_vkCreateDataGraphPipelinesARM(callback_context& cb, VkDevice device, VkDeferredOperationKHR deferredOperation, VkPipelineCache pipelineCache,
	uint32_t createInfoCount, const VkDataGraphPipelineCreateInfoARM* pCreateInfos, const VkAllocationCallbacks* pAllocator, VkPipeline* pPipelines)
{
	(void)cb;
	(void)device;
	(void)deferredOperation;
	(void)pipelineCache;
	(void)pAllocator;
	if (!pCreateInfos || !pPipelines) return;
	for (uint32_t i = 0; i < createInfoCount; i++)
	{
		const uint32_t pipeline_index = index_to_VkPipeline.index(pPipelines[i]);
		if (pipeline_index == CONTAINER_INVALID_INDEX) continue;
		trackedpipeline& pipeline_data = VkPipeline_index.at(pipeline_index);
		pipeline_data.type = VK_PIPELINE_BIND_POINT_DATA_GRAPH_ARM;
		const auto* shader_info = find_data_graph_shader_module_create_info(pCreateInfos[i]);
		if (!shader_info)
		{
			pipeline_data.shader_stages.clear();
			continue;
		}
		pipeline_data.shader_stages.resize(1);
		pipeline_data.shader_stages[0].index = 0;
		copy_data_graph_shader_stage(pipeline_data, pipeline_data.shader_stages[0], *shader_info, cb.reader.current);
	}
}

void postprocess_vkCreateGraphicsPipelines(callback_context& cb, VkDevice device, VkPipelineCache pipelineCache, uint32_t createInfoCount,
	const VkGraphicsPipelineCreateInfo* pCreateInfos, const VkAllocationCallbacks* pAllocator, VkPipeline* pPipelines)
{
	for (uint32_t i = 0; i < createInfoCount; i++)
	{
		const uint32_t pipeline_index = index_to_VkPipeline.index(pPipelines[i]);
		trackedpipeline& pipeline_data = VkPipeline_index.at(pipeline_index);
		pipeline_data.shader_stages.resize(pCreateInfos[i].stageCount);
		for (uint32_t stage = 0; stage < pCreateInfos[i].stageCount; stage++)
		{
			pipeline_data.shader_stages[stage].index = stage;
			copy_shader_stage(pipeline_data, pipeline_data.shader_stages[stage], pCreateInfos[i].pStages[stage], cb.reader.current);
		}
	}
}


void postprocess_vkCreateRayTracingPipelinesKHR(callback_context& cb, VkDevice device, VkDeferredOperationKHR deferredOperation, VkPipelineCache pipelineCache,
	uint32_t createInfoCount, const VkRayTracingPipelineCreateInfoKHR* pCreateInfos, const VkAllocationCallbacks* pAllocator, VkPipeline* pPipelines)
{
	for (uint32_t i = 0; i < createInfoCount; i++)
	{
		const uint32_t pipeline_index = index_to_VkPipeline.index(pPipelines[i]);
		trackedpipeline& pipeline_data = VkPipeline_index.at(pipeline_index);
		pipeline_data.shader_stages.resize(pCreateInfos[i].stageCount);
		for (uint32_t stage = 0; stage < pCreateInfos[i].stageCount; stage++)
		{
			pipeline_data.shader_stages[stage].index = stage;
			copy_shader_stage(pipeline_data, pipeline_data.shader_stages[stage], pCreateInfos[i].pStages[stage], cb.reader.current);
		}
		pipeline_data.raytracing_group_count = pCreateInfos[i].groupCount;
		pipeline_data.raytracing_groups.resize(pCreateInfos[i].groupCount);
		for (uint32_t group = 0; group < pCreateInfos[i].groupCount; group++)
		{
			const VkRayTracingShaderGroupCreateInfoKHR& src = pCreateInfos[i].pGroups[group];
			raytracing_group& dst = pipeline_data.raytracing_groups[group];
			dst.type = src.type;
			dst.general_shader = src.generalShader;
			dst.closest_hit_shader = src.closestHitShader;
			dst.any_hit_shader = src.anyHitShader;
			dst.intersection_shader = src.intersectionShader;
		}
		pipeline_data.raytracing_group_handle_size = 0;
		pipeline_data.raytracing_group_handles.clear();
	}
}

void postprocess_vkGetRayTracingShaderGroupHandlesKHR(callback_context& cb, VkDevice device, VkPipeline pipeline, uint32_t firstGroup,
	uint32_t groupCount, size_t dataSize, void* pData)
{
	if (!pData || groupCount == 0 || dataSize == 0) return;
	const uint32_t pipeline_index = index_to_VkPipeline.index(pipeline);
	trackedpipeline& pipeline_data = VkPipeline_index.at(pipeline_index);
	const size_t handle_size = dataSize / groupCount;
	if (handle_size == 0 || (dataSize % groupCount) != 0)
	{
		DLOG("vkGetRayTracingShaderGroupHandlesKHR has invalid dataSize=%zu for groupCount=%u", dataSize, groupCount);
		return;
	}
	if (pipeline_data.raytracing_group_handle_size == 0)
	{
		pipeline_data.raytracing_group_handle_size = (uint32_t)handle_size;
	}
	else if (pipeline_data.raytracing_group_handle_size != handle_size)
	{
		ABORT("Ray tracing shader group handle size mismatch for pipeline %u", pipeline_index);
	}
	const uint32_t required_groups = std::max(pipeline_data.raytracing_group_count, firstGroup + groupCount);
	pipeline_data.raytracing_group_count = required_groups;
	const size_t required_size = (size_t)required_groups * handle_size;
	if (pipeline_data.raytracing_group_handles.size() < required_size)
	{
		pipeline_data.raytracing_group_handles.resize(required_size);
	}
	std::byte* dst = pipeline_data.raytracing_group_handles.data() + (size_t)firstGroup * handle_size;
	memcpy(dst, pData, dataSize);
}

void postprocess_vkGetRayTracingCaptureReplayShaderGroupHandlesKHR(callback_context& cb, VkDevice device, VkPipeline pipeline, uint32_t firstGroup,
	uint32_t groupCount, size_t dataSize, void* pData)
{
	postprocess_vkGetRayTracingShaderGroupHandlesKHR(cb, device, pipeline, firstGroup, groupCount, dataSize, pData);
}

void postprocess_vkCreateShadersEXT(callback_context& cb, VkDevice device, uint32_t createInfoCount, const VkShaderCreateInfoEXT* pCreateInfos, const VkAllocationCallbacks* pAllocator, VkShaderEXT* pShaders)
{
	(void)cb;
	for (uint32_t i = 0; i < createInfoCount; i++)
	{
		uint32_t shader_index = index_to_VkShaderEXT.index(pShaders[i]);
		auto& obj = VkShaderEXT_index.at(shader_index);
		if (pCreateInfos[i].pSpecializationInfo)
		{
			obj.stage.specialization_constants.resize(pCreateInfos[i].pSpecializationInfo->mapEntryCount);
			memcpy(obj.stage.specialization_constants.data(), pCreateInfos[i].pSpecializationInfo->pMapEntries,
				pCreateInfos[i].pSpecializationInfo->mapEntryCount * sizeof(VkSpecializationMapEntry));
			obj.stage.specialization_data.resize(pCreateInfos[i].pSpecializationInfo->dataSize);
			memcpy(obj.stage.specialization_data.data(), pCreateInfos[i].pSpecializationInfo->pData, pCreateInfos[i].pSpecializationInfo->dataSize);
		}
		if (pCreateInfos[i].codeType == VK_SHADER_CODE_TYPE_SPIRV_EXT && pCreateInfos[i].pCode && pCreateInfos[i].codeSize)
		{
			obj.stage.code.resize(pCreateInfos[i].codeSize / sizeof(uint32_t));
			memcpy(obj.stage.code.data(), pCreateInfos[i].pCode, pCreateInfos[i].codeSize);
			obj.stage.enables_device_address = shader_has_device_addresses(obj.stage.code);
		}
	}
}

void postprocess_vkCmdBindShadersEXT(callback_context& cb, VkCommandBuffer commandBuffer, uint32_t stageCount, const VkShaderStageFlagBits* pStages, const VkShaderEXT* pShaders)
{
	const uint32_t cmdbuffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	auto& cmdbuffer_data = VkCommandBuffer_index.at(cmdbuffer_index);
	trackedcommand cmd { VKCMDBINDSHADERSEXT };
	cmd.source = cb.reader.current;
	cmd.data.bind_shaders_ext.stageCount = stageCount;
	if (stageCount)
	{
		cmd.data.bind_shaders_ext.shader_types = (VkShaderStageFlagBits*)malloc(sizeof(VkShaderStageFlagBits) * stageCount);
		cmd.data.bind_shaders_ext.shader_objects = (uint32_t*)malloc(sizeof(uint32_t) * stageCount);
		for (uint32_t i = 0; i < stageCount; i++)
		{
			cmd.data.bind_shaders_ext.shader_types[i] = pStages[i];
			if (pShaders[i] == VK_NULL_HANDLE)
			{
				cmd.data.bind_shaders_ext.shader_objects[i] = CONTAINER_NULL_VALUE;
			}
			else
			{
				const uint32_t shader_index = index_to_VkShaderEXT.index(pShaders[i]);
				cmd.data.bind_shaders_ext.shader_objects[i] = shader_index;
			}
		}
	}
	else
	{
		cmd.data.bind_shaders_ext.shader_types = nullptr;
		cmd.data.bind_shaders_ext.shader_objects = nullptr;
	}
	cmdbuffer_data.commands.push_back(cmd);
}

void postprocess_vkCmdDispatchDataGraphARM(callback_context& cb, VkCommandBuffer commandBuffer, VkDataGraphPipelineSessionARM session, const VkDataGraphPipelineDispatchInfoARM* pInfo)
{
	const uint32_t cmdbuffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	const uint32_t session_index = index_to_VkDataGraphPipelineSessionARM.index(session);
	if (cmdbuffer_index == CONTAINER_INVALID_INDEX) return;
	auto& cmdbuffer_data = VkCommandBuffer_index.at(cmdbuffer_index);
	trackedcommand cmd { VKCMDDISPATCHDATAGRAPHARM };
	cmd.source = cb.reader.current;
	cmd.data.dispatch_data_graph.session_index = session_index;
	cmd.data.dispatch_data_graph.flags = pInfo ? pInfo->flags : (VkDataGraphPipelineDispatchFlagsARM)0;
	cmdbuffer_data.commands.push_back(cmd);
}

static void fill_trace_rays_regions(trackedcommand& cmd, const VkStridedDeviceAddressRegionKHR* raygen, const VkStridedDeviceAddressRegionKHR* miss,
	const VkStridedDeviceAddressRegionKHR* hit, const VkStridedDeviceAddressRegionKHR* callable)
{
	cmd.data.trace_rays.raygen = raygen ? *raygen : VkStridedDeviceAddressRegionKHR{};
	cmd.data.trace_rays.miss = miss ? *miss : VkStridedDeviceAddressRegionKHR{};
	cmd.data.trace_rays.hit = hit ? *hit : VkStridedDeviceAddressRegionKHR{};
	cmd.data.trace_rays.callable = callable ? *callable : VkStridedDeviceAddressRegionKHR{};
}

void postprocess_vkCmdTraceRaysKHR(callback_context& cb, VkCommandBuffer commandBuffer, const VkStridedDeviceAddressRegionKHR* pRaygenShaderBindingTable,
	const VkStridedDeviceAddressRegionKHR* pMissShaderBindingTable, const VkStridedDeviceAddressRegionKHR* pHitShaderBindingTable,
	const VkStridedDeviceAddressRegionKHR* pCallableShaderBindingTable, uint32_t width, uint32_t height, uint32_t depth)
{
	const uint32_t cmdbuffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	auto& cmdbuffer_data = VkCommandBuffer_index.at(cmdbuffer_index);
	trackedcommand cmd { VKCMDTRACERAYSKHR };
	cmd.source = cb.reader.current;
	cmd.trace_rays_valid = true;
	cmd.data.trace_rays.mode = trackedcommand::TRACE_RAYS_DIRECT;
	fill_trace_rays_regions(cmd, pRaygenShaderBindingTable, pMissShaderBindingTable, pHitShaderBindingTable, pCallableShaderBindingTable);
	cmd.data.trace_rays.width = width;
	cmd.data.trace_rays.height = height;
	cmd.data.trace_rays.depth = depth;
	cmd.data.trace_rays.indirect_device_address = 0;
	cmdbuffer_data.commands.push_back(cmd);
	cmdbuffer_data.pending_raytracing_marker = true;
}

void postprocess_vkCmdTraceRaysIndirectKHR(callback_context& cb, VkCommandBuffer commandBuffer, const VkStridedDeviceAddressRegionKHR* pRaygenShaderBindingTable,
	const VkStridedDeviceAddressRegionKHR* pMissShaderBindingTable, const VkStridedDeviceAddressRegionKHR* pHitShaderBindingTable,
	const VkStridedDeviceAddressRegionKHR* pCallableShaderBindingTable, VkDeviceAddress indirectDeviceAddress)
{
	const uint32_t cmdbuffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	auto& cmdbuffer_data = VkCommandBuffer_index.at(cmdbuffer_index);
	trackedcommand cmd { VKCMDTRACERAYSKHR };
	cmd.source = cb.reader.current;
	cmd.trace_rays_valid = true;
	cmd.data.trace_rays.mode = trackedcommand::TRACE_RAYS_INDIRECT;
	fill_trace_rays_regions(cmd, pRaygenShaderBindingTable, pMissShaderBindingTable, pHitShaderBindingTable, pCallableShaderBindingTable);
	cmd.data.trace_rays.width = 0;
	cmd.data.trace_rays.height = 0;
	cmd.data.trace_rays.depth = 0;
	cmd.data.trace_rays.indirect_device_address = indirectDeviceAddress;
	cmdbuffer_data.commands.push_back(cmd);
	cmdbuffer_data.pending_raytracing_marker = true;
}

void postprocess_vkCmdTraceRaysIndirect2KHR(callback_context& cb, VkCommandBuffer commandBuffer, VkDeviceAddress indirectDeviceAddress)
{
	const uint32_t cmdbuffer_index = index_to_VkCommandBuffer.index(commandBuffer);
	auto& cmdbuffer_data = VkCommandBuffer_index.at(cmdbuffer_index);
	trackedcommand cmd { VKCMDTRACERAYSKHR };
	cmd.source = cb.reader.current;
	cmd.trace_rays_valid = true;
	cmd.data.trace_rays.mode = trackedcommand::TRACE_RAYS_INDIRECT2;
	fill_trace_rays_regions(cmd, nullptr, nullptr, nullptr, nullptr);
	cmd.data.trace_rays.width = 0;
	cmd.data.trace_rays.height = 0;
	cmd.data.trace_rays.depth = 0;
	cmd.data.trace_rays.indirect_device_address = indirectDeviceAddress;
	cmdbuffer_data.commands.push_back(cmd);
	cmdbuffer_data.pending_raytracing_marker = true;
}

void postprocess_vkSubmitDebugUtilsMessageEXT(callback_context& cb, VkInstance instance, VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity, VkDebugUtilsMessageTypeFlagsEXT messageTypes,
                                                  const VkDebugUtilsMessengerCallbackDataEXT* pCallbackData)
{
	if (!pCallbackData) return;
	if (pCallbackData->pObjects && pCallbackData->objectCount > 0 && pCallbackData->pMessage)
	{
		trackable& t = object_trackable(pCallbackData->pObjects[0].objectType, pCallbackData->pObjects[0].objectHandle);
		(void)t;
		DLOG("Marker for %s[%d]: " MAKEBLUE("%s"), pretty_print_VkObjectType(pCallbackData->pObjects[0].objectType), (int)t.index, pCallbackData->pMessage);
	}
	else if (pCallbackData->pMessage)
	{
		DLOG("Marker: " MAKEBLUE("%s"), pCallbackData->pMessage);
	}
}
