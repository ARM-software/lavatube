#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "lavatube.h"
#include "jsoncpp/json/value.h"

struct replay_screenshot_range
{
	uint32_t first = 0;
	uint32_t last = 0;
};

bool parse_replay_screenshot_ranges(const std::string& spec, std::vector<replay_screenshot_range>& out, std::string& error);

class replay_screenshot_handler
{
public:
	void set_prefix(std::string&& prefix);
	void set_ranges(std::vector<replay_screenshot_range>&& ranges);
	bool enabled() const { return !mRanges.empty(); }
	bool is_frame_selected(uint32_t frame);
	// Frame advancement and readback submission are serialized by sync_mutex.
	void record_frame_end(const change_source& source)
	{
		mFrameStart = mFrameEnd;
		mFrameEnd = source;
	}
	struct readback
	{
		VkDevice device = VK_NULL_HANDLE;
		internal_buffer staging;
		VkCommandPool command_pool = VK_NULL_HANDLE;
		VkCommandBuffer command_buffer = VK_NULL_HANDLE;
		VkFence fence = VK_NULL_HANDLE;
		VkFormat format = VK_FORMAT_UNDEFINED;
		uint32_t width = 0;
		uint32_t height = 0;
		Json::Value metadata;
	};

	bool submit(readback& capture, uint32_t frame, VkPhysicalDevice physical_device, VkDevice device, VkQueue queue,
		uint32_t queue_family, VkImage image, VkImageLayout image_layout, VkFormat format, uint32_t width, uint32_t height,
		Json::Value metadata);
	bool finish(readback& capture) const;

private:
	static bool create_resources(VkPhysicalDevice physical_device, uint32_t queue_family, VkDeviceSize size, readback& capture);
	static void destroy_resources(readback& capture);

	std::string mPrefix = "screenshot_frame_";
	std::vector<replay_screenshot_range> mRanges;
	size_t mCurrentRange = 0;
	change_source mFrameStart;
	change_source mFrameEnd;
};
