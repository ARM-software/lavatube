#define CL_USE_DEPRECATED_OPENCL_1_2_APIS
#include <CL/cl.h>
#include <dlfcn.h>

#include "read.h"

struct opencl_replay_state
{
	std::unordered_map<uint32_t, cl_device_id> devices;
	std::unordered_map<uint32_t, cl_context> contexts;
	std::unordered_map<uint32_t, cl_command_queue> queues;
	std::unordered_map<uint32_t, cl_mem> buffers;
	std::unordered_map<uint32_t, cl_program> programs;
	std::unordered_map<uint32_t, cl_kernel> kernels;
	void* library = nullptr;

	~opencl_replay_state();
	void execute(uint16_t call, const opencl_api_packet& packet);
	cl_device_id select_device(uint32_t index, const opencl_device_info& captured);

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
	if (!kernels.empty())
	{
		const auto release = load<decltype(&clReleaseKernel)>("clReleaseKernel");
		for (const auto& entry : kernels) release(entry.second);
	}
	if (!programs.empty())
	{
		const auto release = load<decltype(&clReleaseProgram)>("clReleaseProgram");
		for (const auto& entry : programs) release(entry.second);
	}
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
	if (result != CL_SUCCESS)
	{
		ABORT("OpenCL replay %s failed with %s (%d)", name, opencl_get_result_name(result), (int)result);
	}
}

template <typename Handle>
static Handle opencl_replay_handle(const std::unordered_map<uint32_t, Handle>& handles, uint32_t index, const char* name)
{
	const auto it = handles.find(index);
	if (it == handles.end()) ABORT("OpenCL replay cannot resolve %s index %u on this thread", name, index);
	return it->second;
}

cl_device_id opencl_replay_state::select_device(uint32_t index, const opencl_device_info& captured)
{
	const auto existing = devices.find(index);
	if (existing != devices.end()) return existing->second;

	const int device_override = p__device;
	const char* type_override = p__gpu ? "--gpu" : p__cpu ? "--cpu" : nullptr;
	uint64_t required_type = device_override >= 0 ? UINT64_MAX : captured.type;
	if (p__gpu) required_type = CL_DEVICE_TYPE_GPU;
	if (p__cpu) required_type = CL_DEVICE_TYPE_CPU;

	if (!library)
	{
		library = dlopen("libOpenCL.so.1", RTLD_NOW | RTLD_LOCAL);
		if (!library) ABORT("OpenCL replay cannot open libOpenCL.so.1: %s", dlerror());
	}
	const auto get_platforms = load<decltype(&clGetPlatformIDs)>("clGetPlatformIDs");
	const auto get_devices = load<decltype(&clGetDeviceIDs)>("clGetDeviceIDs");
	const auto get_device_info = load<decltype(&clGetDeviceInfo)>("clGetDeviceInfo");
	const auto get_platform_info = load<decltype(&clGetPlatformInfo)>("clGetPlatformInfo");
	cl_uint count = 0;
	check_opencl_result("clGetPlatformIDs", get_platforms(0, nullptr, &count));
	if (!count) ABORT("OpenCL replay found no platforms");
	std::vector<cl_platform_id> platforms(count);
	check_opencl_result("clGetPlatformIDs", get_platforms(count, platforms.data(), nullptr));

	cl_device_id selected = nullptr;
	opencl_device_info selected_info;
	size_t selected_index = 0;
	size_t device_count = 0;
	int best_rank = -1;
	unsigned best_count = 0;
	for (cl_platform_id platform : platforms)
	{
		count = 0;
		const cl_int result = get_devices(platform, CL_DEVICE_TYPE_ALL, 0, nullptr, &count);
		if (result == CL_DEVICE_NOT_FOUND) continue;
		check_opencl_result("clGetDeviceIDs", result);
		if (!count) continue;
		std::vector<cl_device_id> available(count);
		check_opencl_result("clGetDeviceIDs", get_devices(platform, CL_DEVICE_TYPE_ALL, count, available.data(), nullptr));

		for (cl_device_id device : available)
		{
			// Number the full replay-host list, before any device type filter.
			const size_t device_index = device_count++;
			if (device_override >= 0 && device_index != static_cast<size_t>(device_override)) continue;
			opencl_device_info candidate;
			if (!query_opencl_device_info(device, get_device_info, get_platform_info, candidate)
			    || candidate.little_endian != captured.little_endian
			    || (captured.compiler_available && !candidate.compiler_available))
			{
				continue;
			}
			if (!(candidate.type & required_type))
			{
				if (device_override >= 0 && type_override)
				{
					ABORT("OpenCL replay device %d (%s) does not match %s", device_override,
						candidate.name.c_str(), type_override);
				}
				continue;
			}
			const bool same_model = candidate.vendor_id == captured.vendor_id && candidate.name == captured.name;
			const int rank = same_model ? (candidate.platform_name == captured.platform_name ? 2 : 1) : 0;
			if (rank > best_rank)
			{
				selected = device;
				selected_info = std::move(candidate);
				selected_index = device_index;
				best_rank = rank;
				best_count = 1;
			}
			else if (rank == best_rank)
			{
				best_count++;
			}
		}
	}
	if (!selected)
	{
		if (device_override >= 0)
		{
			if (static_cast<size_t>(device_override) >= device_count)
			{
				ABORT("OpenCL replay --device %d is out of range (%zu devices found)",
					device_override, device_count);
			}
			ABORT("OpenCL replay device %d is unavailable or incompatible with the captured workload", device_override);
		}
		if (type_override)
		{
			ABORT("OpenCL replay %s found no compatible %s device for %s on %s",
				type_override, p__gpu ? "GPU" : "CPU", captured.name.c_str(), captured.platform_name.c_str());
		}
		ABORT("OpenCL replay found no compatible device for %s on %s (type 0x%llx)",
			captured.name.c_str(), captured.platform_name.c_str(), (unsigned long long)captured.type);
	}
	if (!type_override && device_override < 0 && best_rank < 2 && best_count > 1)
	{
		ABORT("OpenCL replay found %u equally compatible devices for %s on %s. Narrow the ICD configuration.",
			best_count, captured.name.c_str(), captured.platform_name.c_str());
	}
	if (type_override || device_override >= 0)
	{
		ILOG("OpenCL replay selected device %zu: %s on %s",
			selected_index, selected_info.name.c_str(), selected_info.platform_name.c_str());
	}
	else if (!best_rank)
	{
		ILOG("OpenCL replay is using %s on %s for captured device %s on %s",
			selected_info.name.c_str(), selected_info.platform_name.c_str(), captured.name.c_str(),
			captured.platform_name.c_str());
	}
	else
	{
		DLOG("OpenCL replay selected %s on %s", selected_info.name.c_str(), selected_info.platform_name.c_str());
	}
	devices.emplace(index, selected);
	return selected;
}

static void CL_CALLBACK opencl_context_diagnostic(const char* message, const void*, size_t, void*)
{
	ELOG("OpenCL replay context: %s", message);
}

static void log_opencl_build_failure(const opencl_replay_state& state, cl_program program)
{
	const auto get_program_info = state.load<decltype(&clGetProgramInfo)>("clGetProgramInfo");
	cl_device_id device;
	if (get_program_info(program, CL_PROGRAM_DEVICES, sizeof(device), &device, nullptr) != CL_SUCCESS) return;

	const auto get_build_info = state.load<decltype(&clGetProgramBuildInfo)>("clGetProgramBuildInfo");
	size_t size = 0;
	if (get_build_info(program, device, CL_PROGRAM_BUILD_LOG, 0, nullptr, &size) != CL_SUCCESS || size <= 1) return;
	std::vector<char> log(size);
	if (get_build_info(program, device, CL_PROGRAM_BUILD_LOG, size, log.data(), nullptr) == CL_SUCCESS)
	{
		ELOG("OpenCL replay compiler build log:\n%s", log.data());
	}
}

void opencl_replay_state::execute(uint16_t call, const opencl_api_packet& packet)
{
	if (packet.result != CL_SUCCESS) return;
	if (call == OPENCL_clGetPlatformIDs || call == OPENCL_clGetDeviceIDs) return;

	const char* name = opencl_get_function_name(call);
	if (!packet.supported)
	{
		if (call == OPENCL_clSetKernelArg && packet.arg_kind == opencl_kernel_arg_kind::unsupported)
		{
			ABORT("OpenCL replay cannot classify argument %u of kernel %u, check capture-time kernel argument metadata",
				packet.arg_index, packet.kernel_index);
		}
		ABORT("OpenCL replay does not support the captured arguments to %s", name);
	}

	cl_int result = CL_SUCCESS;
	switch (call)
	{
	case OPENCL_clCreateContext:
	{
		const cl_device_id device = select_device(packet.device_index, packet.context_device);
		const auto create = load<decltype(&clCreateContext)>(name);
		const cl_context context = create(nullptr, 1, &device,
			packet.context_notify ? opencl_context_diagnostic : nullptr, nullptr, &result);
		check_opencl_result(name, result);
		contexts.emplace(packet.context_index, context);
		break;
	}
	case OPENCL_clCreateCommandQueue:
	case OPENCL_clCreateCommandQueueWithProperties:
	{
		const cl_context context = opencl_replay_handle(contexts, packet.context_index, "context");
		const cl_device_id device = opencl_replay_handle(devices, packet.device_index, "device");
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
	case OPENCL_clCreateProgramWithSource:
	{
		const cl_context context = opencl_replay_handle(contexts, packet.context_index, "context");
		const std::string source(packet.data.begin(), packet.data.end());
		const char* text = source.c_str();
		const size_t length = source.size();
		const auto create = load<decltype(&clCreateProgramWithSource)>(name);
		const cl_program program = create(context, 1, &text, &length, &result);
		check_opencl_result(name, result);
		programs.emplace(packet.program_index, program);
		break;
	}
	case OPENCL_clBuildProgram:
	{
		const cl_program program = opencl_replay_handle(programs, packet.program_index, "program");
		const std::string options(packet.data.begin(), packet.data.end());
		const auto build = load<decltype(&clBuildProgram)>(name);
		result = build(program, 0, nullptr, options.empty() ? nullptr : options.c_str(), nullptr, nullptr);
		if (result != CL_SUCCESS) log_opencl_build_failure(*this, program);
		check_opencl_result(name, result);
		break;
	}
	case OPENCL_clCreateKernel:
	{
		const cl_program program = opencl_replay_handle(programs, packet.program_index, "program");
		const std::string kernel_name(packet.data.begin(), packet.data.end());
		const auto create = load<decltype(&clCreateKernel)>(name);
		const cl_kernel kernel = create(program, kernel_name.c_str(), &result);
		check_opencl_result(name, result);
		kernels.emplace(packet.kernel_index, kernel);
		break;
	}
	case OPENCL_clSetKernelArg:
	{
		const cl_kernel kernel = opencl_replay_handle(kernels, packet.kernel_index, "kernel");
		const auto set = load<decltype(&clSetKernelArg)>(name);
		switch (packet.arg_kind)
		{
		case opencl_kernel_arg_kind::buffer:
		{
			const cl_mem buffer = packet.buffer_index == CONTAINER_NULL_VALUE ? nullptr
				: opencl_replay_handle(buffers, packet.buffer_index, "buffer");
			result = set(kernel, packet.arg_index, sizeof(buffer), &buffer);
			break;
		}
		case opencl_kernel_arg_kind::scalar:
			result = set(kernel, packet.arg_index, packet.data.size(), packet.data.data());
			break;
		case opencl_kernel_arg_kind::local:
			if (packet.size > SIZE_MAX) ABORT("OpenCL replay local argument size does not fit size_t");
			result = set(kernel, packet.arg_index, packet.size, nullptr);
			break;
		default:
			ABORT("Unsupported OpenCL kernel argument kind");
		}
		check_opencl_result(name, result);
		break;
	}
	case OPENCL_clEnqueueNDRangeKernel:
	{
		const cl_command_queue queue = opencl_replay_handle(queues, packet.queue_index, "queue");
		const cl_kernel kernel = opencl_replay_handle(kernels, packet.kernel_index, "kernel");
		size_t offset[3] = {};
		size_t global[3] = {};
		size_t local[3] = {};
		for (uint32_t i = 0; i < packet.work_dim; i++)
		{
			if (packet.global_offset[i] > SIZE_MAX || packet.global_size[i] > SIZE_MAX || packet.local_size[i] > SIZE_MAX)
			{
				ABORT("OpenCL replay work dimensions do not fit size_t");
			}
			offset[i] = packet.global_offset[i];
			global[i] = packet.global_size[i];
			local[i] = packet.local_size[i];
		}
		const auto enqueue = load<decltype(&clEnqueueNDRangeKernel)>(name);
		check_opencl_result(name, enqueue(queue, kernel, packet.work_dim, packet.flags & 1 ? offset : nullptr,
			global, packet.flags & 2 ? local : nullptr, 0, nullptr, nullptr));
		break;
	}
	case OPENCL_clFinish:
	{
		const cl_command_queue queue = opencl_replay_handle(queues, packet.queue_index, "queue");
		check_opencl_result(name, load<decltype(&clFinish)>(name)(queue));
		break;
	}
#include "generated/opencl_replay_auto.inc"
	}
}

static void read_opencl_object_call(lava_file_reader& reader, uint16_t call, opencl_api_packet& packet)
{
	uint64_t payload_size = 0;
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
		payload_size = packet.size;
		break;
	case OPENCL_clCreateProgramWithSource:
		packet.context_index = reader.read_uint32_t();
		packet.program_index = reader.read_uint32_t();
		payload_size = reader.read_uint64_t();
		break;
	case OPENCL_clBuildProgram:
		packet.program_index = reader.read_uint32_t();
		payload_size = reader.read_uint64_t();
		break;
	case OPENCL_clCreateKernel:
		packet.program_index = reader.read_uint32_t();
		packet.kernel_index = reader.read_uint32_t();
		payload_size = reader.read_uint64_t();
		break;
	case OPENCL_clSetKernelArg:
		packet.kernel_index = reader.read_uint32_t();
		packet.arg_index = reader.read_uint32_t();
		packet.arg_kind = static_cast<opencl_kernel_arg_kind>(reader.read_uint8_t());
		packet.buffer_index = reader.read_uint32_t();
		packet.size = reader.read_uint64_t();
		payload_size = reader.read_uint64_t();
		break;
	case OPENCL_clEnqueueNDRangeKernel:
		packet.queue_index = reader.read_uint32_t();
		packet.kernel_index = reader.read_uint32_t();
		packet.work_dim = reader.read_uint32_t();
		packet.flags = reader.read_uint8_t();
		break;
	case OPENCL_clFinish:
		packet.queue_index = reader.read_uint32_t();
		break;
#include "generated/opencl_read_auto.inc"
	default:
		ABORT("OpenCL packet decoder does not support %s", opencl_get_function_name(call));
	}
	packet.supported = reader.read_uint8_t();
	packet.result = reader.read_int32_t();
	if (!packet.supported || packet.result != CL_SUCCESS) return;
	if (call == OPENCL_clCreateContext)
	{
		if (reader.stream_position() == reader.packet_end())
		{
			ABORT("OpenCL context packet has no device identity. Regenerate the trace.");
		}
		opencl_device_info& info = packet.context_device;
		info.type = reader.read_uint64_t();
		info.vendor_id = reader.read_uint32_t();
		info.little_endian = reader.read_uint8_t();
		info.compiler_available = reader.read_uint8_t();
		const char* name = reader.read_string();
		const char* platform = reader.read_string();
		if (!info.type || !name || !platform || reader.stream_position() != reader.packet_end())
		{
			ABORT("Invalid OpenCL context device identity");
		}
		info.name = name;
		info.platform_name = platform;
		return;
	}
	if (call == OPENCL_clEnqueueNDRangeKernel)
	{
		if (packet.work_dim == 0 || packet.work_dim > 3 || packet.flags > 3)
		{
			ABORT("Invalid OpenCL NDRange dimensions");
		}
		const uint32_t dimensions = 1 + ((packet.flags & 1) != 0) + ((packet.flags & 2) != 0);
		if (reader.stream_position() > reader.packet_end()
		    || packet.work_dim * dimensions * sizeof(uint64_t) != reader.packet_end() - reader.stream_position())
		{
			ABORT("Invalid OpenCL NDRange payload size");
		}
		for (uint32_t i = 0; i < packet.work_dim; i++)
		{
			packet.global_offset[i] = packet.flags & 1 ? reader.read_uint64_t() : 0;
			packet.global_size[i] = reader.read_uint64_t();
			packet.local_size[i] = packet.flags & 2 ? reader.read_uint64_t() : 0;
		}
		return;
	}
	if ((call == OPENCL_clEnqueueWriteBuffer || call == OPENCL_clEnqueueReadBuffer) && payload_size == 0)
	{
		ABORT("Invalid OpenCL transfer data size");
	}
	if (reader.stream_position() > reader.packet_end()
	    || payload_size != reader.packet_end() - reader.stream_position())
	{
		ABORT("Invalid OpenCL payload size in %s", opencl_get_function_name(call));
	}
	if (payload_size)
	{
		packet.data.resize(payload_size);
		reader.read_array(packet.data.data(), packet.data.size());
	}
}

uint16_t lava_file_reader::read_opencl_apicall()
{
	const uint16_t apicall = parent->opencl_dictionary.at(read_uint16_t());
	const uint32_t flags = read_uint32_t();
	current.call_id = apicall;
	current.packet_type = PACKET_OPENCL_API_CALL;
	DLOG2("[t%02u f%u %06d] %s", current.thread, current.frame,
	      (int)parent->thread_packet_numbers->at(current.thread).load(std::memory_order_relaxed) + 1,
	      opencl_get_function_name(apicall));

	opencl_api_packet& packet = current_opencl_packet;
	packet.valid = true;
	packet.context_notify = apicall == OPENCL_clCreateContext && (flags & 1);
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
