#define CL_USE_DEPRECATED_OPENCL_1_2_APIS
#include <CL/cl.h>
#include <dlfcn.h>

#include "read.h"

struct opencl_replay_state
{
	struct device_selection
	{
		uint32_t platform_index;
		cl_device_type type;
		uint32_t position;
	};

	// Enumeration gives us an ordinal within the same loader configuration.
	// Defer opening the loader until a recorded object actually needs it.
	std::unordered_map<uint32_t, uint32_t> platform_positions;
	std::unordered_map<uint32_t, device_selection> device_selections;
	std::unordered_map<uint32_t, cl_device_id> devices;
	std::unordered_map<uint32_t, cl_context> contexts;
	std::unordered_map<uint32_t, cl_command_queue> queues;
	std::unordered_map<uint32_t, cl_mem> buffers;
	void* library = nullptr;

	~opencl_replay_state();
	void execute(uint16_t call, const opencl_api_packet& packet);
	cl_device_id select_device(uint32_t index);

	template <typename Function>
	Function load(const char* name) const
	{
		Function function = reinterpret_cast<Function>(dlsym(library, name));
		if (!function) ABORT("OpenCL replay cannot load %s: %s", name, dlerror());
		return function;
	}
};

opencl_replay_state::~opencl_replay_state()
{
	if (!library) return;
	if (!buffers.empty())
	{
		const auto release = load<decltype(&clReleaseMemObject)>("clReleaseMemObject");
		for (const auto& entry : buffers) release(entry.second);
	}
	if (!queues.empty())
	{
		const auto release = load<decltype(&clReleaseCommandQueue)>("clReleaseCommandQueue");
		for (const auto& entry : queues) release(entry.second);
	}
	if (!contexts.empty())
	{
		const auto release = load<decltype(&clReleaseContext)>("clReleaseContext");
		for (const auto& entry : contexts) release(entry.second);
	}
	dlclose(library);
}

void lava_file_reader::destroy_opencl_replay()
{
	delete opencl_replay;
}

static void check_opencl_result(const char* name, cl_int result)
{
	if (result != CL_SUCCESS) ABORT("OpenCL replay %s failed with %d", name, (int)result);
}

template <typename Handle>
static Handle opencl_replay_handle(const std::unordered_map<uint32_t, Handle>& handles, uint32_t index, const char* name)
{
	const auto it = handles.find(index);
	if (it == handles.end()) ABORT("OpenCL replay cannot resolve %s index %u on this thread", name, index);
	return it->second;
}

cl_device_id opencl_replay_state::select_device(uint32_t index)
{
	const auto existing = devices.find(index);
	if (existing != devices.end()) return existing->second;

	const auto selection = device_selections.find(index);
	if (selection == device_selections.end()) ABORT("OpenCL replay device %u has no enumeration on this thread", index);
	const device_selection& device = selection->second;
	const uint32_t platform_position = opencl_replay_handle(platform_positions, device.platform_index, "platform");

	if (!library)
	{
		library = dlopen("libOpenCL.so.1", RTLD_NOW | RTLD_LOCAL);
		if (!library) ABORT("OpenCL replay cannot open libOpenCL.so.1: %s", dlerror());
	}
	const auto get_platforms = load<decltype(&clGetPlatformIDs)>("clGetPlatformIDs");
	const auto get_devices = load<decltype(&clGetDeviceIDs)>("clGetDeviceIDs");
	cl_uint count = 0;
	check_opencl_result("clGetPlatformIDs", get_platforms(0, nullptr, &count));
	if (platform_position >= count) ABORT("OpenCL replay platform position %u is unavailable", platform_position);
	std::vector<cl_platform_id> platforms(count);
	check_opencl_result("clGetPlatformIDs", get_platforms(count, platforms.data(), nullptr));

	const cl_platform_id platform = platforms[platform_position];
	check_opencl_result("clGetDeviceIDs", get_devices(platform, device.type, 0, nullptr, &count));
	if (device.position >= count) ABORT("OpenCL replay device position %u is unavailable", device.position);
	std::vector<cl_device_id> available(count);
	check_opencl_result("clGetDeviceIDs", get_devices(platform, device.type, count, available.data(), nullptr));
	devices.emplace(index, available[device.position]);
	return available[device.position];
}

void opencl_replay_state::execute(uint16_t call, const opencl_api_packet& packet)
{
	if (packet.result != CL_SUCCESS) return;
	if (call == OPENCL_clGetPlatformIDs)
	{
		for (uint32_t i = 0; i < packet.platform_indices.size(); i++)
		{
			const uint32_t index = packet.platform_indices[i];
			if (index != CONTAINER_NULL_VALUE) platform_positions.try_emplace(index, i);
		}
		return;
	}
	if (call == OPENCL_clGetDeviceIDs)
	{
		for (uint32_t i = 0; i < packet.device_indices.size(); i++)
		{
			const uint32_t index = packet.device_indices[i];
			if (index != CONTAINER_NULL_VALUE)
			{
				device_selections.try_emplace(index, device_selection{packet.platform_index, packet.device_type, i});
			}
		}
		return;
	}

	const char* name = opencl_get_function_name(call);
	if (!packet.supported) ABORT("OpenCL replay does not support the captured arguments to %s", name);

	cl_int result = CL_SUCCESS;
	switch (call)
	{
	case OPENCL_clCreateContext:
	{
		const cl_device_id device = select_device(packet.device_index);
		const auto create = load<decltype(&clCreateContext)>(name);
		const cl_context context = create(nullptr, 1, &device, nullptr, nullptr, &result);
		check_opencl_result(name, result);
		contexts.emplace(packet.context_index, context);
		break;
	}
	case OPENCL_clCreateCommandQueue:
	case OPENCL_clCreateCommandQueueWithProperties:
	{
		const cl_context context = opencl_replay_handle(contexts, packet.context_index, "context");
		const cl_device_id device = select_device(packet.device_index);
		cl_command_queue queue;
		if (call == OPENCL_clCreateCommandQueue)
		{
			queue = load<decltype(&clCreateCommandQueue)>(name)(context, device, 0, &result);
		}
		else
		{
			queue = load<decltype(&clCreateCommandQueueWithProperties)>(name)(context, device, nullptr, &result);
		}
		check_opencl_result(name, result);
		queues.emplace(packet.queue_index, queue);
		break;
	}
	case OPENCL_clCreateBuffer:
	{
		const cl_context context = opencl_replay_handle(contexts, packet.context_index, "context");
		if (packet.size > SIZE_MAX) ABORT("OpenCL replay buffer size does not fit size_t");
		const auto create = load<decltype(&clCreateBuffer)>(name);
		const cl_mem buffer = create(context, packet.flags, packet.size, nullptr, &result);
		check_opencl_result(name, result);
		buffers.emplace(packet.buffer_index, buffer);
		break;
	}
	case OPENCL_clEnqueueWriteBuffer:
	case OPENCL_clEnqueueReadBuffer:
	{
		const cl_command_queue queue = opencl_replay_handle(queues, packet.queue_index, "queue");
		const cl_mem buffer = opencl_replay_handle(buffers, packet.buffer_index, "buffer");
		if (packet.offset > SIZE_MAX) ABORT("OpenCL replay transfer offset does not fit size_t");
		if (call == OPENCL_clEnqueueWriteBuffer)
		{
			const auto write = load<decltype(&clEnqueueWriteBuffer)>(name);
			result = write(queue, buffer, CL_TRUE, packet.offset, packet.data.size(), packet.data.data(), 0, nullptr, nullptr);
			check_opencl_result(name, result);
		}
		else
		{
			std::vector<uint8_t> output(packet.data.size());
			const auto read = load<decltype(&clEnqueueReadBuffer)>(name);
			result = read(queue, buffer, CL_TRUE, packet.offset, output.size(), output.data(), 0, nullptr, nullptr);
			check_opencl_result(name, result);
			const auto mismatch = std::mismatch(output.begin(), output.end(), packet.data.begin());
			if (mismatch.first != output.end())
			{
				ABORT("OpenCL replay readback differs at byte %zu (expected %u, got %u)",
					(size_t)(mismatch.first - output.begin()), (unsigned)*mismatch.second, (unsigned)*mismatch.first);
			}
			DLOG("OpenCL replay verified %zu readback bytes", output.size());
		}
		break;
	}
	case OPENCL_clReleaseMemObject:
	{
		const cl_mem buffer = opencl_replay_handle(buffers, packet.buffer_index, "buffer");
		check_opencl_result(name, load<decltype(&clReleaseMemObject)>(name)(buffer));
		buffers.erase(packet.buffer_index);
		break;
	}
	case OPENCL_clReleaseCommandQueue:
	{
		const cl_command_queue queue = opencl_replay_handle(queues, packet.queue_index, "queue");
		check_opencl_result(name, load<decltype(&clReleaseCommandQueue)>(name)(queue));
		queues.erase(packet.queue_index);
		break;
	}
	case OPENCL_clReleaseContext:
	{
		const cl_context context = opencl_replay_handle(contexts, packet.context_index, "context");
		check_opencl_result(name, load<decltype(&clReleaseContext)>(name)(context));
		contexts.erase(packet.context_index);
		break;
	}
	}
}

static void read_opencl_object_call(lava_file_reader& reader, uint16_t call, opencl_api_packet& packet)
{
	switch (call)
	{
	case OPENCL_clCreateContext:
		packet.device_index = reader.read_uint32_t();
		packet.context_index = reader.read_uint32_t();
		break;
	case OPENCL_clCreateCommandQueue:
	case OPENCL_clCreateCommandQueueWithProperties:
		packet.context_index = reader.read_uint32_t();
		packet.device_index = reader.read_uint32_t();
		packet.queue_index = reader.read_uint32_t();
		break;
	case OPENCL_clCreateBuffer:
		packet.context_index = reader.read_uint32_t();
		packet.flags = reader.read_uint64_t();
		packet.size = reader.read_uint64_t();
		packet.buffer_index = reader.read_uint32_t();
		break;
	case OPENCL_clEnqueueWriteBuffer:
	case OPENCL_clEnqueueReadBuffer:
		packet.queue_index = reader.read_uint32_t();
		packet.buffer_index = reader.read_uint32_t();
		packet.offset = reader.read_uint64_t();
		packet.size = reader.read_uint64_t();
		break;
	case OPENCL_clReleaseMemObject:
		packet.buffer_index = reader.read_uint32_t();
		break;
	case OPENCL_clReleaseCommandQueue:
		packet.queue_index = reader.read_uint32_t();
		break;
	case OPENCL_clReleaseContext:
		packet.context_index = reader.read_uint32_t();
		break;
	default:
		ABORT("OpenCL packet decoder does not support %s", opencl_get_function_name(call));
	}
	packet.supported = reader.read_uint8_t();
	packet.result = reader.read_int32_t();
	if ((call == OPENCL_clEnqueueWriteBuffer || call == OPENCL_clEnqueueReadBuffer)
	    && packet.supported && packet.result == CL_SUCCESS)
	{
		if (packet.size == 0 || reader.stream_position() > reader.packet_end()
		    || packet.size != reader.packet_end() - reader.stream_position())
		{
			ABORT("Invalid transfer data size in %s", opencl_get_function_name(call));
		}
		packet.data.resize(packet.size);
		reader.read_array(packet.data.data(), packet.data.size());
	}
}

uint16_t lava_file_reader::read_opencl_apicall()
{
	const uint16_t apicall = parent->opencl_dictionary.at(read_uint16_t());
	(void)read_uint32_t();
	current.call_id = apicall;
	current.packet_type = PACKET_OPENCL_API_CALL;
	DLOG2("[t%02u f%u %06d] %s", current.thread, current.frame,
	      (int)parent->thread_packet_numbers->at(current.thread).load(std::memory_order_relaxed) + 1,
	      opencl_get_function_name(apicall));

	opencl_api_packet& packet = current_opencl_packet;
	packet.valid = true;
	if (apicall == OPENCL_clGetPlatformIDs)
	{
		packet.num_entries = read_uint32_t();
		const uint8_t pointer_flags = read_uint8_t();
		packet.platforms_present = pointer_flags & 1;
		packet.num_platforms_present = pointer_flags & 2;
		packet.num_platforms = read_uint32_t();
		const uint32_t platform_count = read_uint32_t();
		packet.platform_indices.resize(platform_count);
		for (uint32_t i = 0; i < platform_count; i++)
		{
			packet.platform_indices[i] = read_uint32_t();
		}
	}
	else if (apicall == OPENCL_clGetDeviceIDs)
	{
		packet.platform_index = read_uint32_t();
		packet.device_type = read_uint64_t();
		packet.num_entries = read_uint32_t();
		const uint8_t pointer_flags = read_uint8_t();
		packet.devices_present = pointer_flags & 1;
		packet.num_devices_present = pointer_flags & 2;
		packet.platform_present = pointer_flags & 4;
		packet.num_devices = read_uint32_t();
		const uint32_t device_count = read_uint32_t();
		packet.device_indices.resize(device_count);
		for (uint32_t i = 0; i < device_count; i++)
		{
			packet.device_indices[i] = read_uint32_t();
		}
	}
	else
	{
		read_opencl_object_call(*this, apicall, packet);
	}
	if (apicall == OPENCL_clGetPlatformIDs || apicall == OPENCL_clGetDeviceIDs)
	{
		packet.result = read_int32_t();
	}
	if (is_replay() && !p__blackhole)
	{
		if (!opencl_replay) opencl_replay = new opencl_replay_state();
		opencl_replay->execute(apicall, packet);
	}
	api_call_count++;
	return apicall;
}
