#pragma once

#include <CL/cl.h>
#include <cstdint>
#include <string>

struct opencl_device_info
{
	uint64_t type = 0;
	uint32_t vendor_id = 0;
	bool little_endian = false;
	bool compiler_available = false;
	std::string name;
	std::string platform_name;
};

template <typename Query, typename Handle, typename Property>
std::string opencl_info_string(Query query, Handle handle, Property property)
{
	size_t size = 0;
	if (query(handle, property, 0, nullptr, &size) != CL_SUCCESS || size <= 1 || size > UINT16_MAX) return {};
	std::string value(size, '\0');
	if (query(handle, property, size, value.data(), nullptr) != CL_SUCCESS) return {};
	value.pop_back(); // OpenCL includes the terminating null in the size.
	return value;
}

inline bool query_opencl_device_info(cl_device_id device, decltype(&clGetDeviceInfo) get_device_info,
	decltype(&clGetPlatformInfo) get_platform_info, opencl_device_info& info)
{
	if (!get_device_info || !get_platform_info) return false;
	cl_device_type type;
	cl_uint vendor_id;
	cl_bool available, little_endian, compiler_available;
	cl_platform_id platform;
	if (get_device_info(device, CL_DEVICE_AVAILABLE, sizeof(available), &available, nullptr) != CL_SUCCESS || !available
	    || get_device_info(device, CL_DEVICE_TYPE, sizeof(type), &type, nullptr) != CL_SUCCESS
	    || get_device_info(device, CL_DEVICE_VENDOR_ID, sizeof(vendor_id), &vendor_id, nullptr) != CL_SUCCESS
	    || get_device_info(device, CL_DEVICE_ENDIAN_LITTLE, sizeof(little_endian), &little_endian, nullptr) != CL_SUCCESS
	    || get_device_info(device, CL_DEVICE_COMPILER_AVAILABLE, sizeof(compiler_available), &compiler_available, nullptr) != CL_SUCCESS
	    || get_device_info(device, CL_DEVICE_PLATFORM, sizeof(platform), &platform, nullptr) != CL_SUCCESS)
	{
		return false;
	}
	info.type = type & ~static_cast<cl_device_type>(CL_DEVICE_TYPE_DEFAULT);
	info.vendor_id = vendor_id;
	info.little_endian = little_endian;
	info.compiler_available = compiler_available;
	info.name = opencl_info_string(get_device_info, device, CL_DEVICE_NAME);
	info.platform_name = opencl_info_string(get_platform_info, platform, CL_PLATFORM_NAME);
	return info.type && !info.name.empty() && !info.platform_name.empty();
}
