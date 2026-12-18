#include <algorithm>
#include <cstddef>
#include <cstring>

#include "write.h"
#include "opencl_device.h"

static lava_file_writer& begin_opencl_call(lava_writer& instance, opencl_function_id call, uint32_t flags = 0)
{
	instance.ensure_started(get_trace_path("opencl"));
	lava_file_writer& writer = instance.file_writer();
	writer.begin_packet(PACKET_OPENCL_API_CALL);
	writer.write_uint16_t(OPENCL_DICTIONARY_BASE + call);
	writer.write_uint32_t(flags);
	writer.current.call_id = call;
	writer.current.frame = instance.global_frame.load(std::memory_order_relaxed);
	return writer;
}

static cl_int CL_API_CALL trace_clGetPlatformIDs(cl_uint num_entries, cl_platform_id* platforms, cl_uint* num_platforms)
{
	lava_writer& instance = lava_writer::instance();
	opencl_layer_runtime_state& state = instance.opencl_layer;
	if (!state.initialized.load(std::memory_order_acquire) || !state.target_dispatch.clGetPlatformIDs)
	{
		ABORT("clGetPlatformIDs called through an uninitialized OpenCL layer");
	}

	lava_file_writer& writer = begin_opencl_call(instance, OPENCL_clGetPlatformIDs);

	const uint_fast64_t call = state.platform_id_calls.fetch_add(1, std::memory_order_relaxed) + 1;
	DLOG("OpenCL layer intercepted clGetPlatformIDs call %lu", (unsigned long)call);
	(void)call;
	const cl_int result = state.target_dispatch.clGetPlatformIDs(num_entries, platforms, num_platforms);

	const cl_uint returned_num_platforms = result == CL_SUCCESS && num_platforms ? *num_platforms : 0;
	if (result == CL_SUCCESS && num_platforms)
	{
		state.known_platform_count.store(returned_num_platforms, std::memory_order_relaxed);
	}
	cl_uint platform_count = 0;
	if (result == CL_SUCCESS && platforms && num_entries)
	{
		cl_uint available = returned_num_platforms;
		if (!num_platforms)
		{
			available = state.known_platform_count.load(std::memory_order_relaxed);
			if (available == UINT32_MAX)
			{
				cl_uint queried_platform_count = 0;
				const cl_int query_result = state.target_dispatch.clGetPlatformIDs(
					0, nullptr, &queried_platform_count);
				available = query_result == CL_SUCCESS ? queried_platform_count : num_entries;
				if (query_result == CL_SUCCESS)
				{
					state.known_platform_count.store(available, std::memory_order_relaxed);
				}
			}
		}
		platform_count = std::min(num_entries, available);
	}
	std::vector<uint32_t> platform_indices(platform_count, CONTAINER_NULL_VALUE);
	if (platform_count)
	{
		lava::lock_guard lock(frame_mutex);
		for (cl_uint i = 0; i < platform_count; i++)
		{
			if (!platforms[i]) continue;
			trackable* data = nullptr;
			if (state.platform_index.contains(platforms[i]))
			{
				data = state.platform_index.at(platforms[i]);
			}
			else
			{
				data = state.platform_index.add(platforms[i], writer.current);
				data->enter_created();
			}
			platform_indices[i] = data->index;
		}
	}

	uint8_t pointer_flags = 0;
	if (platforms) pointer_flags |= 1;
	if (num_platforms) pointer_flags |= 2;
	writer.write_uint32_t(num_entries);
	writer.write_uint8_t(pointer_flags);
	writer.write_uint32_t(returned_num_platforms);
	writer.write_uint32_t((uint32_t)platform_indices.size());
	writer.write_array(platform_indices.data(), platform_indices.size());
	writer.write_int32_t(result);
	writer.end_packet();
	return result;
}

static cl_int CL_API_CALL trace_clGetDeviceIDs(cl_platform_id platform, cl_device_type device_type,
	cl_uint num_entries, cl_device_id* devices, cl_uint* num_devices)
{
	lava_writer& instance = lava_writer::instance();
	opencl_layer_runtime_state& state = instance.opencl_layer;
	if (!state.initialized.load(std::memory_order_acquire) || !state.target_dispatch.clGetDeviceIDs)
	{
		ABORT("clGetDeviceIDs called through an uninitialized OpenCL layer");
	}

	lava_file_writer& writer = begin_opencl_call(instance, OPENCL_clGetDeviceIDs);

	const uint_fast64_t call = state.device_id_calls.fetch_add(1, std::memory_order_relaxed) + 1;
	DLOG("OpenCL layer intercepted clGetDeviceIDs call %lu", (unsigned long)call);
	(void)call;
	const cl_int result = state.target_dispatch.clGetDeviceIDs(
		platform, device_type, num_entries, devices, num_devices);
	const cl_uint returned_num_devices = result == CL_SUCCESS && num_devices ? *num_devices : 0;

	cl_uint device_count = 0;
	if (result == CL_SUCCESS && devices && num_entries)
	{
		cl_uint available = returned_num_devices;
		if (!num_devices)
		{
			cl_uint queried_device_count = 0;
			const cl_int query_result = state.target_dispatch.clGetDeviceIDs(
				platform, device_type, 0, nullptr, &queried_device_count);
			if (query_result == CL_SUCCESS) available = queried_device_count;
			else ELOG("Failed to query returned clGetDeviceIDs count: %d", query_result);
		}
		device_count = std::min(num_entries, available);
	}

	uint32_t platform_index = CONTAINER_INVALID_INDEX;
	std::vector<uint32_t> device_indices(device_count, CONTAINER_NULL_VALUE);
	{
		lava::lock_guard lock(frame_mutex);
		if (platform && state.platform_index.contains(platform))
		{
			platform_index = state.platform_index.at(platform)->index;
		}
		else if (platform && (result == CL_SUCCESS || result == CL_DEVICE_NOT_FOUND))
		{
			trackable* platform_data = state.platform_index.add(platform, writer.current);
			platform_data->enter_created();
			platform_index = platform_data->index;
		}

		for (cl_uint i = 0; i < device_count; i++)
		{
			if (!devices[i]) continue;
			trackedcldevice* data = nullptr;
			if (state.device_index.contains(devices[i]))
			{
				data = state.device_index.at(devices[i]);
				assert(data->parent_platform_index == platform_index);
			}
			else
			{
				data = state.device_index.add(devices[i], writer.current);
				data->parent_platform_index = platform_index;
				data->enter_created();
			}
			device_indices[i] = data->index;
		}
	}

	uint8_t pointer_flags = 0;
	if (devices) pointer_flags |= 1;
	if (num_devices) pointer_flags |= 2;
	if (platform) pointer_flags |= 4;
	writer.write_uint32_t(platform_index);
	writer.write_uint64_t(device_type);
	writer.write_uint32_t(num_entries);
	writer.write_uint8_t(pointer_flags);
	writer.write_uint32_t(returned_num_devices);
	writer.write_uint32_t((uint32_t)device_indices.size());
	writer.write_array(device_indices.data(), device_indices.size());
	writer.write_int32_t(result);
	writer.end_packet();
	return result;
}

static lava_file_writer& begin_opencl_object_call(opencl_function_id call, uint32_t flags = 0)
{
	lava_writer& instance = lava_writer::instance();
	lava_file_writer& writer = begin_opencl_call(instance, call, flags);
	instance.opencl_layer.object_calls.fetch_add(1, std::memory_order_relaxed);
	return writer;
}

template <typename Handle, typename Record>
static uint32_t opencl_index(const trace_remap<Handle, Record>& records, Handle handle)
{
	if (!handle) return CONTAINER_NULL_VALUE;
	lava::lock_guard lock(frame_mutex);
	return records.contains(handle) ? records.at(handle)->index : CONTAINER_INVALID_INDEX;
}

template <typename Handle>
static uint32_t track_opencl_object(trace_remap<Handle, trackable>& records, Handle handle,
	const change_source& source)
{
	if (!handle) return CONTAINER_NULL_VALUE;
	lava::lock_guard lock(frame_mutex);
	trackable* data = records.add(handle, source);
	data->enter_created();
	return data->index;
}

static void end_opencl_object_call(lava_file_writer& writer, bool supported, cl_int result)
{
	writer.write_uint8_t(supported);
	writer.write_int32_t(result);
	writer.end_packet();
}

static cl_context CL_API_CALL trace_clCreateContext(const cl_context_properties* properties,
	cl_uint num_devices, const cl_device_id* devices, void (CL_CALLBACK* notify)(const char*, const void*, size_t, void*), void* user_data, cl_int* error)
{
	opencl_layer_runtime_state& state = lava_writer::instance().opencl_layer;
	cl_int result;
	cl_context context = state.target_dispatch.clCreateContext(properties, num_devices, devices,
		notify, user_data, error ? error : &result);
	if (error) result = *error;

	const uint32_t device = num_devices == 1 && devices && result == CL_SUCCESS
		? opencl_index(state.device_index, devices[0]) : CONTAINER_INVALID_INDEX;
	// Replay substitutes a diagnostic callback for notifications without application state.
	bool supported = num_devices == 1 && devices && !user_data && (!properties || !properties[0]);
	opencl_device_info info;
	if (supported && result == CL_SUCCESS)
	{
		supported = device != CONTAINER_INVALID_INDEX
			&& query_opencl_device_info(devices[0], state.target_dispatch.clGetDeviceInfo,
				state.target_dispatch.clGetPlatformInfo, info);
	}

	lava_file_writer& writer = begin_opencl_object_call(OPENCL_clCreateContext, notify != nullptr);
	writer.write_uint32_t(device);
	writer.write_uint32_t(track_opencl_object(state.context_index, context, writer.current));
	writer.write_uint8_t(supported);
	writer.write_int32_t(result);
	if (supported && result == CL_SUCCESS)
	{
		writer.write_uint64_t(info.type);
		writer.write_uint32_t(info.vendor_id);
		writer.write_uint8_t(info.little_endian);
		writer.write_uint8_t(info.compiler_available);
		writer.write_string(info.name);
		writer.write_string(info.platform_name);
	}
	writer.end_packet();
	return context;
}

static void record_opencl_queue(opencl_function_id call, cl_context context, cl_device_id device,
	cl_command_queue queue, bool supported, cl_int result)
{
	opencl_layer_runtime_state& state = lava_writer::instance().opencl_layer;
	lava_file_writer& writer = begin_opencl_object_call(call);
	writer.write_uint32_t(opencl_index(state.context_index, context));
	writer.write_uint32_t(opencl_index(state.device_index, device));
	writer.write_uint32_t(track_opencl_object(state.queue_index, queue, writer.current));
	end_opencl_object_call(writer, supported, result);
}

static cl_command_queue CL_API_CALL trace_clCreateCommandQueue(cl_context context, cl_device_id device,
	cl_command_queue_properties properties, cl_int* error)
{
	opencl_layer_runtime_state& state = lava_writer::instance().opencl_layer;
	cl_int result;
	cl_command_queue queue = state.target_dispatch.clCreateCommandQueue(context, device, properties, error ? error : &result);
	record_opencl_queue(OPENCL_clCreateCommandQueue, context, device, queue, properties == 0, error ? *error : result);
	return queue;
}

static cl_command_queue CL_API_CALL trace_clCreateCommandQueueWithProperties(cl_context context,
	cl_device_id device, const cl_queue_properties* properties, cl_int* error)
{
	opencl_layer_runtime_state& state = lava_writer::instance().opencl_layer;
	cl_int result;
	cl_command_queue queue = state.target_dispatch.clCreateCommandQueueWithProperties(
		context, device, properties, error ? error : &result);
	record_opencl_queue(OPENCL_clCreateCommandQueueWithProperties, context, device, queue,
		!properties || !properties[0], error ? *error : result);
	return queue;
}

static cl_mem CL_API_CALL trace_clCreateBuffer(cl_context context, cl_mem_flags flags, size_t size,
	void* host_ptr, cl_int* error)
{
	opencl_layer_runtime_state& state = lava_writer::instance().opencl_layer;
	cl_int result;
	cl_mem buffer = state.target_dispatch.clCreateBuffer(context, flags, size, host_ptr, error ? error : &result);
	lava_file_writer& writer = begin_opencl_object_call(OPENCL_clCreateBuffer);
	writer.write_uint32_t(opencl_index(state.context_index, context));
	writer.write_uint64_t(flags);
	writer.write_uint64_t(size);
	writer.write_uint32_t(track_opencl_object(state.buffer_index, buffer, writer.current));
	end_opencl_object_call(writer, !host_ptr, error ? *error : result);
	return buffer;
}

static void write_opencl_data_call(lava_file_writer& writer, size_t size, const void* data,
	bool supported, cl_int result)
{
	// Packet size includes the header and is represented as a uint32_t.
	supported = supported && size <= UINT32_MAX - 64;
	writer.write_uint64_t(size);
	writer.write_uint8_t(supported);
	writer.write_int32_t(result);
	if (supported && result == CL_SUCCESS && size)
	{
		writer.write_array(static_cast<const uint8_t*>(data), size);
	}
	writer.end_packet();
}

static void record_opencl_transfer(opencl_function_id call, cl_command_queue queue, cl_mem buffer,
	cl_bool blocking, size_t offset, size_t size, const void* data, cl_uint num_events,
	const cl_event* wait_list, cl_event* event, cl_int result)
{
	opencl_layer_runtime_state& state = lava_writer::instance().opencl_layer;
	lava_file_writer& writer = begin_opencl_object_call(call);
	writer.write_uint32_t(opencl_index(state.queue_index, queue));
	writer.write_uint32_t(opencl_index(state.buffer_index, buffer));
	writer.write_uint64_t(offset);
	const bool supported = blocking == CL_TRUE && !num_events && !wait_list && !event && data;
	write_opencl_data_call(writer, size, data, supported, result);
}

static cl_int CL_API_CALL trace_clEnqueueWriteBuffer(cl_command_queue queue, cl_mem buffer, cl_bool blocking,
	size_t offset, size_t size, const void* data, cl_uint num_events, const cl_event* wait_list, cl_event* event)
{
	opencl_layer_runtime_state& state = lava_writer::instance().opencl_layer;
	const cl_int result = state.target_dispatch.clEnqueueWriteBuffer(queue, buffer, blocking,
		offset, size, data, num_events, wait_list, event);
	record_opencl_transfer(OPENCL_clEnqueueWriteBuffer, queue, buffer, blocking, offset, size, data,
		num_events, wait_list, event, result);
	return result;
}

static cl_int CL_API_CALL trace_clEnqueueReadBuffer(cl_command_queue queue, cl_mem buffer, cl_bool blocking,
	size_t offset, size_t size, void* data, cl_uint num_events, const cl_event* wait_list, cl_event* event)
{
	opencl_layer_runtime_state& state = lava_writer::instance().opencl_layer;
	const cl_int result = state.target_dispatch.clEnqueueReadBuffer(queue, buffer, blocking,
		offset, size, data, num_events, wait_list, event);
	record_opencl_transfer(OPENCL_clEnqueueReadBuffer, queue, buffer, blocking, offset, size, data,
		num_events, wait_list, event, result);
	return result;
}

static cl_program CL_API_CALL trace_clCreateProgramWithSource(cl_context context, cl_uint count,
	const char** strings, const size_t* lengths, cl_int* error)
{
	opencl_layer_runtime_state& state = lava_writer::instance().opencl_layer;
	cl_int result;
	cl_program program = state.target_dispatch.clCreateProgramWithSource(
		context, count, strings, lengths, error ? error : &result);
	if (error) result = *error;
	const char* source = result == CL_SUCCESS && count == 1 ? strings[0] : nullptr;
	const size_t size = source ? (lengths && lengths[0] ? lengths[0] : strlen(source)) : 0;

	lava_file_writer& writer = begin_opencl_object_call(OPENCL_clCreateProgramWithSource);
	writer.write_uint32_t(opencl_index(state.context_index, context));
	writer.write_uint32_t(track_opencl_object(state.program_index, program, writer.current));
	write_opencl_data_call(writer, size, source, source != nullptr, result);
	return program;
}

static cl_int CL_API_CALL trace_clBuildProgram(cl_program program, cl_uint num_devices, const cl_device_id* devices,
	const char* options, void (CL_CALLBACK* notify)(cl_program, void*), void* user_data)
{
	opencl_layer_runtime_state& state = lava_writer::instance().opencl_layer;
	const cl_int result = state.target_dispatch.clBuildProgram(program, num_devices, devices, options, notify, user_data);
	lava_file_writer& writer = begin_opencl_object_call(OPENCL_clBuildProgram);
	writer.write_uint32_t(opencl_index(state.program_index, program));
	const bool supported = !num_devices && !devices && !notify && !user_data;
	const size_t size = supported && result == CL_SUCCESS && options ? strlen(options) : 0;
	write_opencl_data_call(writer, size, options, supported, result);
	return result;
}

static cl_kernel CL_API_CALL trace_clCreateKernel(cl_program program, const char* name, cl_int* error)
{
	opencl_layer_runtime_state& state = lava_writer::instance().opencl_layer;
	cl_int result;
	cl_kernel kernel = state.target_dispatch.clCreateKernel(program, name, error ? error : &result);
	if (error) result = *error;
	lava_file_writer& writer = begin_opencl_object_call(OPENCL_clCreateKernel);
	writer.write_uint32_t(opencl_index(state.program_index, program));
	writer.write_uint32_t(track_opencl_object(state.kernel_index, kernel, writer.current));
	const size_t size = result == CL_SUCCESS && name ? strlen(name) : 0;
	write_opencl_data_call(writer, size, name, size != 0, result);
	return kernel;
}

static opencl_kernel_arg_kind get_opencl_arg_kind(const cl_icd_dispatch& dispatch, cl_kernel kernel, cl_uint index)
{
	if (!dispatch.clGetKernelArgInfo) return opencl_kernel_arg_kind::unsupported;
	cl_kernel_arg_address_qualifier address;
	if (dispatch.clGetKernelArgInfo(kernel, index, CL_KERNEL_ARG_ADDRESS_QUALIFIER,
		sizeof(address), &address, nullptr) != CL_SUCCESS)
	{
		return opencl_kernel_arg_kind::unsupported;
	}
	switch (address)
	{
	case CL_KERNEL_ARG_ADDRESS_GLOBAL:
	case CL_KERNEL_ARG_ADDRESS_CONSTANT:
		return opencl_kernel_arg_kind::buffer;
	case CL_KERNEL_ARG_ADDRESS_LOCAL:
		return opencl_kernel_arg_kind::local;
	case CL_KERNEL_ARG_ADDRESS_PRIVATE:
	{
		char type[128];
		if (dispatch.clGetKernelArgInfo(kernel, index, CL_KERNEL_ARG_TYPE_NAME,
			sizeof(type), type, nullptr) == CL_SUCCESS && strcmp(type, "sampler_t") != 0)
		{
			return opencl_kernel_arg_kind::scalar;
		}
		break;
	}
	}
	return opencl_kernel_arg_kind::unsupported;
}

static cl_int CL_API_CALL trace_clSetKernelArg(cl_kernel kernel, cl_uint index, size_t size, const void* value)
{
	opencl_layer_runtime_state& state = lava_writer::instance().opencl_layer;
	const cl_int result = state.target_dispatch.clSetKernelArg(kernel, index, size, value);
	const opencl_kernel_arg_kind kind = result == CL_SUCCESS
		? get_opencl_arg_kind(state.target_dispatch, kernel, index) : opencl_kernel_arg_kind::unsupported;
	uint32_t buffer_index = CONTAINER_INVALID_INDEX;
	bool supported = false;
	switch (kind)
	{
	case opencl_kernel_arg_kind::buffer:
		if (size == sizeof(cl_mem))
		{
			cl_mem buffer = nullptr;
			if (value) memcpy(&buffer, value, sizeof(buffer));
			buffer_index = opencl_index(state.buffer_index, buffer);
			supported = buffer_index != CONTAINER_INVALID_INDEX;
		}
		break;
	case opencl_kernel_arg_kind::scalar:
		supported = value && size;
		break;
	case opencl_kernel_arg_kind::local:
		supported = !value && size;
		break;
	case opencl_kernel_arg_kind::unsupported:
		break;
	}

	lava_file_writer& writer = begin_opencl_object_call(OPENCL_clSetKernelArg);
	writer.write_uint32_t(opencl_index(state.kernel_index, kernel));
	writer.write_uint32_t(index);
	writer.write_uint8_t(static_cast<uint8_t>(kind));
	writer.write_uint32_t(buffer_index);
	writer.write_uint64_t(size);
	const size_t data_size = kind == opencl_kernel_arg_kind::scalar ? size : 0;
	write_opencl_data_call(writer, data_size, value, supported, result);
	return result;
}

static cl_int CL_API_CALL trace_clEnqueueNDRangeKernel(cl_command_queue queue, cl_kernel kernel, cl_uint work_dim,
	const size_t* global_offset, const size_t* global_size, const size_t* local_size, cl_uint num_events,
	const cl_event* wait_list, cl_event* event)
{
	opencl_layer_runtime_state& state = lava_writer::instance().opencl_layer;
	const cl_int result = state.target_dispatch.clEnqueueNDRangeKernel(queue, kernel, work_dim,
		global_offset, global_size, local_size, num_events, wait_list, event);
	lava_file_writer& writer = begin_opencl_object_call(OPENCL_clEnqueueNDRangeKernel);
	writer.write_uint32_t(opencl_index(state.queue_index, queue));
	writer.write_uint32_t(opencl_index(state.kernel_index, kernel));
	writer.write_uint32_t(work_dim);
	writer.write_uint8_t((global_offset ? 1 : 0) | (local_size ? 2 : 0));
	const bool supported = work_dim > 0 && work_dim <= 3 && global_size && !num_events && !wait_list && !event;
	writer.write_uint8_t(supported);
	writer.write_int32_t(result);
	if (supported && result == CL_SUCCESS)
	{
		for (cl_uint i = 0; i < work_dim; i++)
		{
			if (global_offset) writer.write_uint64_t(global_offset[i]);
			writer.write_uint64_t(global_size[i]);
			if (local_size) writer.write_uint64_t(local_size[i]);
		}
	}
	writer.end_packet();
	return result;
}

static cl_int CL_API_CALL trace_clFinish(cl_command_queue queue)
{
	opencl_layer_runtime_state& state = lava_writer::instance().opencl_layer;
	const cl_int result = state.target_dispatch.clFinish(queue);
	lava_file_writer& writer = begin_opencl_object_call(OPENCL_clFinish);
	writer.write_uint32_t(opencl_index(state.queue_index, queue));
	end_opencl_object_call(writer, true, result);
	return result;
}

template <typename Handle>
static cl_int release_opencl_object(opencl_function_id call, trace_remap<Handle, trackable>& records,
	cl_int (CL_API_CALL* release)(Handle), Handle handle)
{
	const uint32_t index = opencl_index(records, handle);
	const cl_int result = release(handle);
	lava_file_writer& writer = begin_opencl_object_call(call);
	writer.write_uint32_t(index);
	if (result == CL_SUCCESS && index != CONTAINER_INVALID_INDEX && index != CONTAINER_NULL_VALUE)
	{
		lava::lock_guard lock(frame_mutex);
		if (records.contains(handle) && records.at(handle)->index == index)
		{
			records.unset(handle, writer.current)->enter_destroyed();
		}
	}
	end_opencl_object_call(writer, true, result);
	return result;
}

#include "generated/opencl_layer_auto.inc"

static cl_int initialize_opencl_layer(cl_uint num_entries, const cl_icd_dispatch* target_dispatch,
	cl_uint* num_entries_ret, const cl_icd_dispatch** layer_dispatch_ret)
{
	if (!target_dispatch || !num_entries_ret || !layer_dispatch_ret || num_entries == 0
	    || !target_dispatch->clGetPlatformIDs)
	{
		return CL_INVALID_VALUE;
	}

	lava_writer& writer = lava_writer::instance();
	opencl_layer_runtime_state& state = writer.opencl_layer;
	lava::lock_guard lock(frame_mutex);

	const cl_uint state_entries = sizeof(state.layer_dispatch) / sizeof(void*);
	const cl_uint copy_entries = std::min(num_entries, state_entries);
	memset(&state.target_dispatch, 0, sizeof(state.target_dispatch));
	memset(&state.layer_dispatch, 0, sizeof(state.layer_dispatch));
	memcpy(&state.target_dispatch, target_dispatch, copy_entries * sizeof(void*));
	memcpy(&state.layer_dispatch, target_dispatch, copy_entries * sizeof(void*));
	install_opencl_wrappers(state, copy_entries);
	state.known_platform_count.store(UINT32_MAX, std::memory_order_relaxed);
	state.initialized.store(true, std::memory_order_release);

	*num_entries_ret = copy_entries;
	*layer_dispatch_ret = &state.layer_dispatch;
	DLOG("Initialized OpenCL layer with %u dispatch entries using writer %p", copy_entries, (void*)&writer);
	return CL_SUCCESS;
}

extern "C" EXPORT CL_API_ENTRY cl_int CL_API_CALL clGetLayerInfo(cl_layer_info param_name,
	size_t param_value_size, void* param_value, size_t* param_value_size_ret)
{
	if (param_name == CL_LAYER_API_VERSION)
	{
		if (param_value && param_value_size < sizeof(cl_layer_api_version)) return CL_INVALID_VALUE;
		if (param_value) *(cl_layer_api_version*)param_value = CL_LAYER_API_VERSION_100;
		if (param_value_size_ret) *param_value_size_ret = sizeof(cl_layer_api_version);
		return CL_SUCCESS;
	}
	if (param_name == CL_LAYER_NAME)
	{
		const char layer_name[] = "Lavatube OpenCL capture layer";
		if (param_value && param_value_size < sizeof(layer_name)) return CL_INVALID_VALUE;
		if (param_value) memcpy(param_value, layer_name, sizeof(layer_name));
		if (param_value_size_ret) *param_value_size_ret = sizeof(layer_name);
		return CL_SUCCESS;
	}
	return CL_INVALID_VALUE;
}

extern "C" EXPORT CL_API_ENTRY cl_int CL_API_CALL clInitLayer(cl_uint num_entries,
	const cl_icd_dispatch* target_dispatch, cl_uint* num_entries_ret,
	const cl_icd_dispatch** layer_dispatch_ret)
{
	return initialize_opencl_layer(num_entries, target_dispatch, num_entries_ret, layer_dispatch_ret);
}

extern "C" EXPORT CL_API_ENTRY cl_int CL_API_CALL clInitLayerWithProperties(cl_uint num_entries,
	const cl_icd_dispatch* target_dispatch, cl_uint* num_entries_ret,
	const cl_icd_dispatch** layer_dispatch_ret, const cl_layer_properties* properties)
{
	if (properties && properties[0] != CL_LAYER_PROPERTIES_LIST_END) return CL_INVALID_PROPERTY;
	return initialize_opencl_layer(num_entries, target_dispatch, num_entries_ret, layer_dispatch_ret);
}

extern "C" EXPORT CL_API_ENTRY cl_int CL_API_CALL clDeinitLayer(void)
{
	lava_writer& writer = lava_writer::instance();
	{
		lava::lock_guard lock(frame_mutex);
		opencl_layer_runtime_state& state = writer.opencl_layer;
		DLOG("Deinitialized OpenCL layer after %lu clGetPlatformIDs and %lu clGetDeviceIDs calls",
		     (unsigned long)state.platform_id_calls.load(std::memory_order_relaxed),
		     (unsigned long)state.device_id_calls.load(std::memory_order_relaxed));
		state.initialized.store(false, std::memory_order_release);
	}
	trace_finalize_if_inactive();
	return CL_SUCCESS;
}
