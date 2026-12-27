/* vulkan_renderer.h
 *
 * A Vulkan rendering path that draws into the SAME X11 window the engine
 * already creates, via VK_KHR_xlib_surface. Plain C, no C++ features.
 *
 * This is written in stages so each layer can be verified on its own:
 *   stage 1  instance -> surface -> swapchain -> render pass -> clear
 *   stage 2  pipeline + shaders + a real triangle
 *   stage 3  the actual scene
 *
 * Validation layers are enabled when available, because getting a Vulkan
 * swapchain wrong otherwise fails silently with a black window.
 */

#pragma once

/* this macro must be defined before vulkan.h for the X11 specific types and
   entry points to be declared at all */
#define VK_USE_PLATFORM_XLIB_KHR

#include <X11/Xlib.h>
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <math.h>
#include "shaders_generated.h"

#define internal static
#define global_variable static

#define VK_CHECK(expr)                                                        \
	do {                                                                       \
		VkResult vk_check_result_ = (expr);                                   \
		if (vk_check_result_ != VK_SUCCESS) {                                  \
			fprintf(stderr, "Vulkan error %d at %s:%d (%s)\n",                  \
			        (int)vk_check_result_, __FILE__, __LINE__, #expr);          \
			return false;                                                      \
		}                                                                      \
	} while (0)

/* same, for use inside void functions */
#define VK_CHECK_VOID(expr)                                                   \
	do {                                                                       \
		VkResult vk_check_result_ = (expr);                                   \
		if (vk_check_result_ != VK_SUCCESS) {                                  \
			fprintf(stderr, "Vulkan error %d at %s:%d (%s)\n",                  \
			        (int)vk_check_result_, __FILE__, __LINE__, #expr);          \
			return;                                                            \
		}                                                                      \
	} while (0)

/* fixed number of frames in flight. Two is the usual minimum and is enough
   to keep the GPU fed while the CPU builds the next frame. */
#define vk_frames_in_flight 2
#define vk_max_swapchain_images 8

/* clip space depth range and fog need these, kept in step with the software
   renderer's near_plane and far_plane in main.cpp */
#define vk_near_plane 0.05f
#define vk_far_plane  1000.0f

/* Vertex buffer size, in vertices.
   Defined here rather than in main.cpp because this header is included before
   the scene budget, and the two must agree: a buffer smaller than the scene
   can hold truncates the tail of the frame silently. main.cpp's
   scene_max_triangles is the budget this size has to satisfy, and a compile
   time check there fails the build if the two ever drift apart. */
#define vk_vertex_capacity 270003

/* a world space position plus a flat colour, 24 bytes, matches the vertex
   input declared in scene.vert */
typedef struct {
	float x, y, z;
	float r, g, b;
} vk_vertex;

static vk_vertex vk_vertex_make(float x, float y, float z, float r, float g, float b) {
	vk_vertex v;
	v.x = x; v.y = y; v.z = z;
	v.r = r; v.g = g; v.b = b;
	return v;
}

/* per frame description handed to the renderer */
typedef struct {
	float cam_x, cam_y, cam_z;
	float yaw, pitch;
	/* derived from the software renderer's focal length so both paths use
	   the same projection, which is what makes comparing them meaningful */
	float fov_y;
	float clear_r, clear_g, clear_b;
	float horizon_r, horizon_g, horizon_b;
	/* named to avoid clashing with the sky_*_r macros in main.cpp */
	float top_r, top_g, top_b;
	/* the screen row the horizon lands on, in pixels, matching the software
	   renderer's anchoring so the gradient lines up */
	float horizon_y;
} vk_frame;

typedef struct {
	/* instance / device */
	VkInstance instance;
	VkPhysicalDevice physical_device;
	VkDevice device;
	VkQueue queue;
	uint32_t queue_family;
	VkSurfaceKHR surface;

	/* swapchain */
	VkSwapchainKHR swapchain;
	VkFormat swapchain_format;
	VkExtent2D extent;
	VkImage swapchain_images[vk_max_swapchain_images];
	uint32_t swapchain_image_count;
	VkSemaphore image_available[vk_frames_in_flight];
	VkSemaphore render_finished[vk_frames_in_flight];
	VkFence in_flight[vk_frames_in_flight];

	/* render targets */
	VkRenderPass render_pass;
	VkFramebuffer framebuffers[vk_max_swapchain_images];
	VkImageView color_image_views[vk_max_swapchain_images];  /* owned, must be freed */
	VkImage depth_image;
	VkImageView depth_image_view;
	VkDeviceMemory depth_image_memory;

	/* command recording */
	VkCommandPool command_pool;
	VkCommandBuffer command_buffers[vk_frames_in_flight];

	/* stage 2: pipeline + geometry */
	VkPipelineLayout pipeline_layout;
	VkPipeline pipeline;
	VkDescriptorSetLayout descriptor_set_layout;
	VkDescriptorSet descriptor_set;
	VkPipelineColorBlendAttachmentState blend_attachment[2];

	VkBuffer vertex_buffer;
	VkDeviceMemory vertex_buffer_memory;
	uint32_t vertex_buffer_capacity;

	/* transient per-frame scratch, avoids reallocating every frame */
	void *vertex_mapped;
	VkDeviceSize vertex_mapped_capacity;

	uint32_t frame_index;
	bool framebuffer_need_rebuild;
	bool initialised;
} vk_context;

/* ---------------------------------------------------------------- helpers */

static uint32_t vk_find_memory_type(vk_context *vk, uint32_t type_bits,
                                    VkMemoryPropertyFlags properties) {

	VkPhysicalDeviceMemoryProperties mem_props;
	vkGetPhysicalDeviceMemoryProperties(vk->physical_device, &mem_props);

	for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
		if ((type_bits & (1u << i)) &&
		    (mem_props.memoryTypes[i].propertyFlags & properties) == properties) {
			return i;
		}
	}
	return UINT32_MAX;
}

static bool vk_check_extension_supported(const VkExtensionProperties *extensions,
                                         uint32_t count, const char *name) {

	for (uint32_t i = 0; i < count; ++i) {
		if (strcmp(extensions[i].extensionName, name) == 0) {return true;}
	}
	return false;
}

/* --------------------------------------------------------- swapchain setup */

static bool vk_create_swapchain(vk_context *vk, uint32_t width, uint32_t height) {

	VkSurfaceCapabilitiesKHR caps;
	VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk->physical_device,
	                                                   vk->surface, &caps));

	if (caps.currentExtent.width != UINT32_MAX) {
		vk->extent.width  = caps.currentExtent.width;
		vk->extent.height = caps.currentExtent.height;
	} else {
		vk->extent.width  = width;
		vk->extent.height = height;
	}

	uint32_t format_count = 0;
	vkGetPhysicalDeviceSurfaceFormatsKHR(vk->physical_device, vk->surface,
	                                      &format_count, NULL);
	if (format_count == 0) {return false;}

	VkSurfaceFormatKHR formats[32];
	if (format_count > 32) {format_count = 32;}
	vkGetPhysicalDeviceSurfaceFormatsKHR(vk->physical_device, vk->surface,
	                                      &format_count, formats);

	/* prefer 8 bit BGR so the bytes line up with what the software renderer
	   already writes, otherwise fall back to whatever the surface offers */
	VkSurfaceFormatKHR chosen = formats[0];
	for (uint32_t i = 0; i < format_count; ++i) {
		if (formats[i].format == VK_FORMAT_B8G8R8A8_UNORM) {chosen = formats[i]; break;}
	}
	vk->swapchain_format = chosen.format;

	uint32_t desired = caps.minImageCount + 1;
	if (caps.maxImageCount > 0 && desired > caps.maxImageCount) {
		desired = caps.maxImageCount;
	}
	if (desired > vk_max_swapchain_images) {desired = vk_max_swapchain_images;}

	vkDestroySwapchainKHR(vk->device, vk->swapchain, NULL);
	vk->swapchain = VK_NULL_HANDLE;

	VkSwapchainCreateInfoKHR ci;
	memset(&ci, 0, sizeof ci);
	ci.sType            = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
	ci.surface          = vk->surface;
	ci.minImageCount    = desired;
	ci.imageFormat      = chosen.format;
	ci.imageColorSpace  = chosen.colorSpace;
	ci.imageExtent      = vk->extent;
	ci.imageArrayLayers = 1;
	ci.imageUsage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
	ci.preTransform     = caps.currentTransform;
	ci.compositeAlpha   = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
	ci.presentMode      = VK_PRESENT_MODE_FIFO_KHR;   /* vsync, always supported */
	ci.clipped          = VK_TRUE;
	ci.oldSwapchain     = VK_NULL_HANDLE;

	fprintf(stderr, "vulkan: surface caps min=%u max=%u currentExtent=%ux%u\n",
	        caps.minImageCount, caps.maxImageCount,
	        caps.currentExtent.width, caps.currentExtent.height);

	VkResult swapchain_result = vkCreateSwapchainKHR(vk->device, &ci, NULL, &vk->swapchain);
	if (swapchain_result != VK_SUCCESS) {
		fprintf(stderr, "vulkan: vkCreateSwapchainKHR failed with %d\n",
		        (int)swapchain_result);
		return false;
	}

	/* the incoming *pSwapchainImageCount is the capacity of pSwapchainImages,
	   so passing 0 alongside a real array is treated as an empty array and
	   comes back VK_INCOMPLETE. Ask for the count first. */
	vk->swapchain_image_count = 0;
	VK_CHECK(vkGetSwapchainImagesKHR(vk->device, vk->swapchain,
	                                 &vk->swapchain_image_count, NULL));

	if (vk->swapchain_image_count == 0) {
		fprintf(stderr, "vulkan: swapchain has no images\n");
		return false;
	}
	if (vk->swapchain_image_count > vk_max_swapchain_images) {
		fprintf(stderr, "vulkan: %u swapchain images exceeds cap %d\n",
		        vk->swapchain_image_count, vk_max_swapchain_images);
		return false;
	}

	VK_CHECK(vkGetSwapchainImagesKHR(vk->device, vk->swapchain,
	                                 &vk->swapchain_image_count,
	                                 vk->swapchain_images));

	fprintf(stderr, "vulkan: swapchain returned %u images\n", vk->swapchain_image_count);
	return true;
}

static bool vk_create_render_pass(vk_context *vk) {

	VkAttachmentDescription attachments[2];
	memset(attachments, 0, sizeof attachments);

	attachments[0].format         = vk->swapchain_format;
	attachments[0].samples        = VK_SAMPLE_COUNT_1_BIT;
	attachments[0].loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachments[0].storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
	attachments[0].stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[0].initialLayout  = VK_IMAGE_LAYOUT_UNDEFINED;
	attachments[0].finalLayout    = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

	attachments[1].format         = VK_FORMAT_D32_SFLOAT;
	attachments[1].samples        = VK_SAMPLE_COUNT_1_BIT;
	attachments[1].loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachments[1].storeOp        = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[1].stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[1].initialLayout  = VK_IMAGE_LAYOUT_UNDEFINED;
	attachments[1].finalLayout    = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

	VkAttachmentReference color_ref;
	color_ref.attachment = 0;
	color_ref.layout     = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

	VkAttachmentReference depth_ref;
	depth_ref.attachment = 1;
	depth_ref.layout     = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

	VkSubpassDescription subpass;
	memset(&subpass, 0, sizeof subpass);
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &color_ref;
	subpass.pDepthStencilAttachment = &depth_ref;

	VkSubpassDependency dependency[2];
	memset(dependency, 0, sizeof dependency);
	dependency[0].srcSubpass = VK_SUBPASS_EXTERNAL;
	dependency[0].dstSubpass = 0;
	dependency[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
	                              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
	dependency[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
	                              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
	dependency[0].srcAccessMask = 0;
	dependency[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
	                               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	dependency[1].srcSubpass = 0;
	dependency[1].dstSubpass = VK_SUBPASS_EXTERNAL;
	dependency[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependency[1].dstStageMask = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
	dependency[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dependency[1].dstAccessMask = 0;

	VkRenderPassCreateInfo rp;
	memset(&rp, 0, sizeof rp);
	rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	rp.attachmentCount = 2;
	rp.pAttachments = attachments;
	rp.subpassCount = 1;
	rp.pSubpasses = &subpass;
	rp.dependencyCount = 2;
	rp.pDependencies = dependency;

	VK_CHECK(vkCreateRenderPass(vk->device, &rp, NULL, &vk->render_pass));
	return true;
}

static bool vk_create_depth_target(vk_context *vk) {

	VkImageCreateInfo image_info;
	memset(&image_info, 0, sizeof image_info);
	image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image_info.imageType = VK_IMAGE_TYPE_2D;
	image_info.format = VK_FORMAT_D32_SFLOAT;
	image_info.extent.width = vk->extent.width;
	image_info.extent.height = vk->extent.height;
	image_info.extent.depth = 1;
	image_info.mipLevels = 1;
	image_info.arrayLayers = 1;
	image_info.samples = VK_SAMPLE_COUNT_1_BIT;
	image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
	image_info.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
	image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

	VK_CHECK(vkCreateImage(vk->device, &image_info, NULL, &vk->depth_image));

	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(vk->device, vk->depth_image, &req);

	VkMemoryAllocateInfo alloc;
	memset(&alloc, 0, sizeof alloc);
	alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	alloc.allocationSize = req.size;
	alloc.memoryTypeIndex = vk_find_memory_type(vk, req.memoryTypeBits,
	                                            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	VK_CHECK(vkAllocateMemory(vk->device, &alloc, NULL, &vk->depth_image_memory));
	VK_CHECK(vkBindImageMemory(vk->device, vk->depth_image,
	                           vk->depth_image_memory, 0));

	VkImageViewCreateInfo view;
	memset(&view, 0, sizeof view);
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = vk->depth_image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = VK_FORMAT_D32_SFLOAT;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
	view.subresourceRange.baseMipLevel = 0;
	view.subresourceRange.levelCount = 1;
	view.subresourceRange.baseArrayLayer = 0;
	view.subresourceRange.layerCount = 1;

	VK_CHECK(vkCreateImageView(vk->device, &view, NULL, &vk->depth_image_view));
	return true;
}

static bool vk_create_framebuffers(vk_context *vk) {

	for (uint32_t i = 0; i < vk_max_swapchain_images; ++i) {
		if (vk->framebuffers[i] != VK_NULL_HANDLE) {
			vkDestroyFramebuffer(vk->device, vk->framebuffers[i], NULL);
			vk->framebuffers[i] = VK_NULL_HANDLE;
		}
		/* the framebuffer does not own its views, so these have to go too */
		if (vk->color_image_views[i] != VK_NULL_HANDLE) {
			vkDestroyImageView(vk->device, vk->color_image_views[i], NULL);
			vk->color_image_views[i] = VK_NULL_HANDLE;
		}
	}

	for (uint32_t i = 0; i < vk->swapchain_image_count; ++i) {
		VkImageView color_view;
		VkImageViewCreateInfo view;
		memset(&view, 0, sizeof view);
		view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
		view.image = vk->swapchain_images[i];
		view.viewType = VK_IMAGE_VIEW_TYPE_2D;
		view.format = vk->swapchain_format;
		view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		view.subresourceRange.levelCount = 1;
		view.subresourceRange.layerCount = 1;
		VK_CHECK(vkCreateImageView(vk->device, &view, NULL, &color_view));

		VkImageView attachments[2] = {color_view, vk->depth_image_view};
		vk->color_image_views[i] = color_view;

		VkFramebufferCreateInfo fb;
		memset(&fb, 0, sizeof fb);
		fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
		fb.renderPass = vk->render_pass;
		fb.attachmentCount = 2;
		fb.pAttachments = attachments;
		fb.width = vk->extent.width;
		fb.height = vk->extent.height;
		fb.layers = 1;

		VkResult r = vkCreateFramebuffer(vk->device, &fb, NULL, &vk->framebuffers[i]);
		if (r != VK_SUCCESS) {
			vkDestroyImageView(vk->device, color_view, NULL);
			fprintf(stderr, "framebuffer %u failed (%d)\n", i, (int)r);
			return false;
		}
		/* the render pass retains the view */
	}
	return true;
}

/* --------------------------------------------------------------- matrices
 *
 * Column major, m[column * 4 + row], which is what GLSL expects for a mat4.
 * The view matrix is built from the same yaw then pitch convention the
 * software renderer uses, so both paths agree on where the camera is.
 */

static void vk_mat4_identity(float *m) {
	for (int i = 0; i < 16; ++i) {m[i] = 0.0f;}
	m[0] = m[5] = m[10] = m[15] = 1.0f;
}

/* out = a * b */
static void vk_mat4_mul(float *out, const float *a, const float *b) {
	float temp[16];
	for (int col = 0; col < 4; ++col) {
		for (int row = 0; row < 4; ++row) {
			float sum = 0.0f;
			for (int k = 0; k < 4; ++k) {
				sum += a[k * 4 + row] * b[col * 4 + k];
			}
			temp[col * 4 + row] = sum;
		}
	}
	memcpy(out, temp, sizeof temp);
}

/* Vulkan clip space: y points down and depth runs 0 to 1, unlike OpenGL. */
static void vk_mat4_perspective(float *m, float fov_y_radians, float aspect,
                                float near_plane, float far_plane) {

	float focal = 1.0f / tanf(fov_y_radians * 0.5f);
	vk_mat4_identity(m);
	m[0]  = focal / aspect;
	m[5]  = -focal;                                 /* flip Y for Vulkan */
	m[10] = far_plane / (near_plane - far_plane);
	m[11] = -1.0f;
	m[14] = (near_plane * far_plane) / (near_plane - far_plane);
}

/* Rotation part is rows (cy, 0, -sy), (-sp*sy, cp, -sp*cy), (cp*sy, sp, cp*cy)
   and the translation is that same rotation applied to minus the camera
   position. This is the matrix form of the software renderer's
   world_to_view. */
static void vk_mat4_view(float *m, float cam_x, float cam_y, float cam_z,
                         float yaw, float pitch) {

	float cy = cosf(yaw),   sy = sinf(yaw);
	float cp = cosf(pitch), sp = sinf(pitch);

	/* Columns, not rows: Vulkan and GLSL both take mat4 as four columns and
	   the shader evaluates view_proj * vec4(pos, 1).

	   These must be exactly world_to_view's matrix. world_to_view is the
	   reference the software rasteriser uses, and this one used to be its
	   transpose, which yawed the opposite way and ignored pitch entirely
	   (column 0 held the pitch-zero value). Any disagreement here means the
	   GPU shows a different world from the software path.

	   Column c is how the corresponding world axis maps into view space:
	     x -> ( cy, -sp*sy,  cp*sy)
	     y -> (  0,   cp,     sp   )
	     z -> (-sy, -sp*cy,  cp*cy )
	   which is yaw first, then pitch, matching world_to_view's order. */
	float r0[3] = { cy,      -sp*sy,  cp*sy };
	float r1[3] = { 0.0f,    cp,      sp     };
	float r2[3] = { -sy,     -sp*cy,  cp*cy  };

	/* Translation is -(R * camera), so the camera itself maps to the view
	   origin. R * camera picks the x component out of EVERY column, not the
	   camera dot every row: dotting each row with the camera is R transposed
	   times camera, which only agrees when yaw and pitch are zero. That is
	   why the world looked right at spawn and drifted once you turned. */
	float tx = r0[0]*cam_x + r1[0]*cam_y + r2[0]*cam_z;
	float ty = r0[1]*cam_x + r1[1]*cam_y + r2[1]*cam_z;
	float tz = r0[2]*cam_x + r1[2]*cam_y + r2[2]*cam_z;

	for (int row = 0; row < 3; ++row) {
		m[row]      = r0[row];
		m[4  + row] = r1[row];
		m[8  + row] = r2[row];
		m[12 + row] = (row == 0) ? -tx : (row == 1) ? -ty : -tz;
	}
	m[3] = m[7] = m[11] = 0.0f;
	m[15] = 1.0f;
}

/* ------------------------------------------------------- pipeline and mesh */

static bool vk_create_pipeline(vk_context *vk) {

	VkShaderModuleCreateInfo vert_ci, frag_ci;
	memset(&vert_ci, 0, sizeof vert_ci);
	vert_ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	vert_ci.codeSize = SCENE_VERT_SPV_SIZE_BYTES;
	vert_ci.pCode = SCENE_VERT_SPV;

	memset(&frag_ci, 0, sizeof frag_ci);
	frag_ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	frag_ci.codeSize = SCENE_FRAG_SPV_SIZE_BYTES;
	frag_ci.pCode = SCENE_FRAG_SPV;

	VkShaderModule vert_module, frag_module;
	VK_CHECK(vkCreateShaderModule(vk->device, &vert_ci, NULL, &vert_module));
	VK_CHECK(vkCreateShaderModule(vk->device, &frag_ci, NULL, &frag_module));

	VkPipelineShaderStageCreateInfo stages[2];
	memset(stages, 0, sizeof stages);
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = vert_module;
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = frag_module;
	stages[1].pName = "main";

	VkVertexInputBindingDescription binding;
	binding.binding = 0;
	binding.stride = sizeof(vk_vertex);
	binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

	VkVertexInputAttributeDescription attributes[2];
	memset(attributes, 0, sizeof attributes);
	attributes[0].location = 0;
	attributes[0].binding = 0;
	attributes[0].format = VK_FORMAT_R32G32B32_SFLOAT;
	attributes[0].offset = offsetof(vk_vertex, x);
	attributes[1].location = 1;
	attributes[1].binding = 0;
	attributes[1].format = VK_FORMAT_R32G32B32_SFLOAT;
	attributes[1].offset = offsetof(vk_vertex, r);

	VkPipelineVertexInputStateCreateInfo vertex_input;
	memset(&vertex_input, 0, sizeof vertex_input);
	vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	vertex_input.vertexBindingDescriptionCount = 1;
	vertex_input.pVertexBindingDescriptions = &binding;
	vertex_input.vertexAttributeDescriptionCount = 2;
	vertex_input.pVertexAttributeDescriptions = attributes;

	VkPipelineInputAssemblyStateCreateInfo input_assembly;
	memset(&input_assembly, 0, sizeof input_assembly);
	input_assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	input_assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

	VkViewport viewport;
	viewport.x = 0.0f;
	viewport.y = 0.0f;
	viewport.width = (float)vk->extent.width;
	viewport.height = (float)vk->extent.height;
	viewport.minDepth = 0.0f;
	viewport.maxDepth = 1.0f;

	VkRect2D scissor;
	scissor.offset.x = 0;
	scissor.offset.y = 0;
	scissor.extent = vk->extent;

	VkPipelineViewportStateCreateInfo viewport_state;
	memset(&viewport_state, 0, sizeof viewport_state);
	viewport_state.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewport_state.viewportCount = 1;
	viewport_state.pViewports = &viewport;
	viewport_state.scissorCount = 1;
	viewport_state.pScissors = &scissor;

	VkPipelineRasterizationStateCreateInfo raster;
	memset(&raster, 0, sizeof raster);
	raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = VK_CULL_MODE_BACK_BIT;   /* scene winding is outward */
	raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.lineWidth = 1.0f;

	VkPipelineMultisampleStateCreateInfo multisample;
	memset(&multisample, 0, sizeof multisample);
	multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	VkPipelineDepthStencilStateCreateInfo depth_stencil;
	memset(&depth_stencil, 0, sizeof depth_stencil);
	depth_stencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
	depth_stencil.depthTestEnable = VK_TRUE;
	depth_stencil.depthWriteEnable = VK_TRUE;
	depth_stencil.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
	depth_stencil.maxDepthBounds = 1.0f;

	VkPipelineColorBlendAttachmentState blend;
	memset(&blend, 0, sizeof blend);
	blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
	                       VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

	/* Alpha blending, so the placement ghost can be see-through.
	   The scene, sky and HUD all output alpha 1.0, so for them the blend is a
	   no-op and the existing renderer-versus-software comparison is unchanged.
	   SRC_ALPHA / ONE_MINUS_SRC_ALPHA is the standard "over" operator; with
	   alpha 1 it reduces to src, which is exactly the previous behaviour. */
	blend.blendEnable = VK_TRUE;
	blend.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
	blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	blend.colorBlendOp = VK_BLEND_OP_ADD;
	blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	blend.alphaBlendOp = VK_BLEND_OP_ADD;

	VkPipelineColorBlendStateCreateInfo color_blend;
	memset(&color_blend, 0, sizeof color_blend);
	color_blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	color_blend.attachmentCount = 1;
	color_blend.pAttachments = &blend;

	VkPushConstantRange push_range;
	push_range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	push_range.offset = 0;
	push_range.size = 28 * sizeof(float); /* mat4 + three vec4, within the 128 byte minimum */

	VkPipelineLayoutCreateInfo layout_ci;
	memset(&layout_ci, 0, sizeof layout_ci);
	layout_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout_ci.pushConstantRangeCount = 1;
	layout_ci.pPushConstantRanges = &push_range;

	VK_CHECK(vkCreatePipelineLayout(vk->device, &layout_ci, NULL, &vk->pipeline_layout));

	VkGraphicsPipelineCreateInfo pipeline_ci;
	memset(&pipeline_ci, 0, sizeof pipeline_ci);
	pipeline_ci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	pipeline_ci.stageCount = 2;
	pipeline_ci.pStages = stages;
	pipeline_ci.pVertexInputState = &vertex_input;
	pipeline_ci.pInputAssemblyState = &input_assembly;
	pipeline_ci.pViewportState = &viewport_state;
	pipeline_ci.pRasterizationState = &raster;
	pipeline_ci.pMultisampleState = &multisample;
	pipeline_ci.pDepthStencilState = &depth_stencil;
	pipeline_ci.pColorBlendState = &color_blend;
	pipeline_ci.layout = vk->pipeline_layout;
	pipeline_ci.renderPass = vk->render_pass;
	pipeline_ci.subpass = 0;

	VkResult created = vkCreateGraphicsPipelines(vk->device, VK_NULL_HANDLE, 1,
	                                            &pipeline_ci, NULL, &vk->pipeline);
	/* the modules are only needed during creation */
	vkDestroyShaderModule(vk->device, vert_module, NULL);
	vkDestroyShaderModule(vk->device, frag_module, NULL);
	if (created != VK_SUCCESS) {
		fprintf(stderr, "vulkan: pipeline creation failed (%d)\n", (int)created);
		return false;
	}
	return true;
}

static bool vk_create_vertex_buffer(vk_context *vk, VkDeviceSize capacity) {

	VkBufferCreateInfo buffer_ci;
	memset(&buffer_ci, 0, sizeof buffer_ci);
	buffer_ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer_ci.size = capacity;
	buffer_ci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
	buffer_ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

	VK_CHECK(vkCreateBuffer(vk->device, &buffer_ci, NULL, &vk->vertex_buffer));

	VkMemoryRequirements req;
	vkGetBufferMemoryRequirements(vk->device, vk->vertex_buffer, &req);

	VkMemoryAllocateInfo alloc;
	memset(&alloc, 0, sizeof alloc);
	alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	alloc.allocationSize = req.size;
	alloc.memoryTypeIndex = vk_find_memory_type(vk, req.memoryTypeBits,
	                                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
	                                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

	VK_CHECK(vkAllocateMemory(vk->device, &alloc, NULL, &vk->vertex_buffer_memory));
	VK_CHECK(vkBindBufferMemory(vk->device, vk->vertex_buffer,
	                            vk->vertex_buffer_memory, 0));

	/* mapped once and left mapped: the scene is rebuilt every frame, and
	   re-mapping per frame would be a needless syscall */
	VK_CHECK(vkMapMemory(vk->device, vk->vertex_buffer_memory, 0, VK_WHOLE_SIZE,
	                     0, &vk->vertex_mapped));

	vk->vertex_buffer_capacity = (uint32_t)(capacity / sizeof(vk_vertex));
	return true;
}

/* ------------------------------------------------------------------ init */

static bool vk_init(vk_context *vk, Display *xdisplay, Window window,
                    uint32_t width, uint32_t height) {

	memset(vk, 0, sizeof *vk);
	vk->frame_index = 0;

	/* validation layer, if it is installed */
	VkApplicationInfo app;
	memset(&app, 0, sizeof app);
	app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	app.pApplicationName = "handmade-engine";
	app.applicationVersion = 1;
	app.pEngineName = "handmade";
	app.engineVersion = 1;
	app.apiVersion = VK_API_VERSION_1_3;

	uint32_t available = 0;
	vkEnumerateInstanceLayerProperties(&available, NULL);
	VkLayerProperties layers[64];
	if (available > 64) {available = 64;}
	vkEnumerateInstanceLayerProperties(&available, layers);

	const char *layer_names[1];
	uint32_t layer_count = 0;
	for (uint32_t i = 0; i < available; ++i) {
		if (strcmp(layers[i].layerName, "VK_LAYER_KHRONOS_validation") == 0) {
			layer_names[layer_count++] = "VK_LAYER_KHRONOS_validation";
		}
	}
	if (layer_count > 0) {
		fprintf(stderr, "vulkan: validation layer enabled\n");
	}

	VkInstanceCreateInfo instance_ci;
	memset(&instance_ci, 0, sizeof instance_ci);
	instance_ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	instance_ci.pApplicationInfo = &app;
	instance_ci.enabledLayerCount = layer_count;
	instance_ci.ppEnabledLayerNames = layer_names;

	const char *instance_extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME,
	                                     VK_KHR_XLIB_SURFACE_EXTENSION_NAME};
	instance_ci.enabledExtensionCount = 2;
	instance_ci.ppEnabledExtensionNames = instance_extensions;

	/* verify the extensions we need are actually offered, rather than
	   discovering it later as a confusing vkCreateXlibSurfaceKHR failure */
	VkExtensionProperties ext_props[128];
	uint32_t ext_count = 128;
	vkEnumerateInstanceExtensionProperties(NULL, &ext_count, ext_props);

	for (uint32_t i = 0; i < instance_ci.enabledExtensionCount; ++i) {
		const char *required = instance_extensions[i];
		if (!vk_check_extension_supported(ext_props, ext_count, required)) {
			fprintf(stderr, "vulkan: required instance extension %s is missing\n",
			        required);
			return false;
		}
	}

	VK_CHECK(vkCreateInstance(&instance_ci, NULL, &vk->instance));

	/* NOTE: this header set (1.4.309) does not declare the generic
	   VkSurfaceCreateInfoKHR / vkCreateSurfaceKHR at all, and the loader
	   does not export that symbol either. The platform specific entry point
	   is both available and the recommended way to do this anyway. */
	VkXlibSurfaceCreateInfoKHR xlib_ci;
	memset(&xlib_ci, 0, sizeof xlib_ci);
	xlib_ci.sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR;
	xlib_ci.dpy = xdisplay;
	xlib_ci.window = window;

	if (vkCreateXlibSurfaceKHR(vk->instance, &xlib_ci, NULL, &vk->surface) != VK_SUCCESS) {
		fprintf(stderr, "vulkan: could not create X11 surface\n");
		return false;
	}

	uint32_t device_count = 0;
	vkEnumeratePhysicalDevices(vk->instance, &device_count, NULL);
	if (device_count == 0) {fprintf(stderr, "vulkan: no devices\n"); return false;}

	VkPhysicalDevice devices[8];
	if (device_count > 8) {device_count = 8;}
	vkEnumeratePhysicalDevices(vk->instance, &device_count, devices);

	/* prefer a real GPU over a software one */
	vk->physical_device = devices[0];
	for (uint32_t i = 0; i < device_count; ++i) {
		VkPhysicalDeviceProperties props;
		vkGetPhysicalDeviceProperties(devices[i], &props);
		if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
			vk->physical_device = devices[i];
		}
	}

	VkPhysicalDeviceProperties chosen;
	vkGetPhysicalDeviceProperties(vk->physical_device, &chosen);
	fprintf(stderr, "vulkan: using %s\n", chosen.deviceName);

	uint32_t family_count = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(vk->physical_device, &family_count, NULL);
	VkQueueFamilyProperties families[16];
	if (family_count > 16) {family_count = 16;}
	vkGetPhysicalDeviceQueueFamilyProperties(vk->physical_device, &family_count, families);

	bool found_family = false;
	for (uint32_t i = 0; i < family_count; ++i) {
		VkBool32 present_supported = VK_FALSE;
		vkGetPhysicalDeviceSurfaceSupportKHR(vk->physical_device, i,
		                                     vk->surface, &present_supported);
		if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present_supported) {
			vk->queue_family = i;
			found_family = true;
			break;
		}
	}
	if (!found_family) {fprintf(stderr, "vulkan: no graphics+present queue\n"); return false;}

	float priority = 1.0f;
	VkDeviceQueueCreateInfo queue_ci;
	memset(&queue_ci, 0, sizeof queue_ci);
	queue_ci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue_ci.queueFamilyIndex = vk->queue_family;
	queue_ci.queueCount = 1;
	queue_ci.pQueuePriorities = &priority;

	const char *device_extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};

	VkDeviceCreateInfo device_ci;
	memset(&device_ci, 0, sizeof device_ci);
	device_ci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	device_ci.queueCreateInfoCount = 1;
	device_ci.pQueueCreateInfos = &queue_ci;
	device_ci.enabledExtensionCount = 1;
	device_ci.ppEnabledExtensionNames = device_extensions;

	VK_CHECK(vkCreateDevice(vk->physical_device, &device_ci, NULL, &vk->device));
	vkGetDeviceQueue(vk->device, vk->queue_family, 0, &vk->queue);

	if (!vk_create_swapchain(vk, width, height)) {return false;}
	if (!vk_create_render_pass(vk)) {return false;}
	if (!vk_create_depth_target(vk)) {return false;}
	if (!vk_create_framebuffers(vk)) {return false;}
	if (!vk_create_pipeline(vk)) {return false;}
	/* Sized from the capacity constant above, which main.cpp checks against the
	   scene triangle budget at compile time. */
	if (!vk_create_vertex_buffer(vk, sizeof(vk_vertex) * vk_vertex_capacity))
		{return false;}

	VkCommandPoolCreateInfo pool_ci;
	memset(&pool_ci, 0, sizeof pool_ci);
	pool_ci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool_ci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pool_ci.queueFamilyIndex = vk->queue_family;
	VK_CHECK(vkCreateCommandPool(vk->device, &pool_ci, NULL, &vk->command_pool));

	VkCommandBufferAllocateInfo cba;
	memset(&cba, 0, sizeof cba);
	cba.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	cba.commandPool = vk->command_pool;
	cba.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cba.commandBufferCount = vk_frames_in_flight;
	VK_CHECK(vkAllocateCommandBuffers(vk->device, &cba, vk->command_buffers));

	VkSemaphoreCreateInfo sem_ci;
	memset(&sem_ci, 0, sizeof sem_ci);
	sem_ci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

	VkFenceCreateInfo fence_ci;
	memset(&fence_ci, 0, sizeof fence_ci);
	fence_ci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	fence_ci.flags = VK_FENCE_CREATE_SIGNALED_BIT;

	for (uint32_t i = 0; i < vk_frames_in_flight; ++i) {
		VK_CHECK(vkCreateSemaphore(vk->device, &sem_ci, NULL, &vk->image_available[i]));
		VK_CHECK(vkCreateSemaphore(vk->device, &sem_ci, NULL, &vk->render_finished[i]));
		VK_CHECK(vkCreateFence(vk->device, &fence_ci, NULL, &vk->in_flight[i]));
	}

	vk->initialised = true;
	fprintf(stderr, "vulkan: swapchain %ux%u, %u images, format %d\n",
	        vk->extent.width, vk->extent.height,
	        vk->swapchain_image_count, (int)vk->swapchain_format);
	return true;
}

static bool vk_needs_rebuild(const vk_context *vk, uint32_t width, uint32_t height) {
	return vk->extent.width != width || vk->extent.height != height;
}

static bool vk_rebuild(vk_context *vk, uint32_t width, uint32_t height) {

	vkDeviceWaitIdle(vk->device);

	if (vk->depth_image != VK_NULL_HANDLE) {
		vkDestroyImage(vk->device, vk->depth_image, NULL);
		vkFreeMemory(vk->device, vk->depth_image_memory, NULL);
		vk->depth_image = VK_NULL_HANDLE;
		vk->depth_image_view = VK_NULL_HANDLE;
	}

	if (!vk_create_swapchain(vk, width, height)) {return false;}
	if (!vk_create_render_pass(vk)) {return false;}
	if (!vk_create_depth_target(vk)) {return false;}
	if (!vk_create_framebuffers(vk)) {return false;}
	/* the pipeline bakes in the render pass and the extent, so both go again */
	if (vk->pipeline != VK_NULL_HANDLE) {
		vkDestroyPipeline(vk->device, vk->pipeline, NULL);
		vk->pipeline = VK_NULL_HANDLE;
	}
	if (!vk_create_pipeline(vk)) {return false;}
	return true;
}

/* ---------------------------------------------------------------- render */

/* ghost_first_vertex / ghost_vertex_count describe the placement preview, a
   range of world geometry drawn between the scene and the HUD at a low alpha.
   Pass 0 for none. */
static void vk_render(vk_context *vk, const vk_frame *frame,
                      const vk_vertex *vertices, uint32_t vertex_count,
                      uint32_t hud_first_vertex, uint32_t hud_vertex_count,
                      uint32_t ghost_first_vertex, uint32_t ghost_vertex_count,
                      float ghost_alpha) {

	if (!vk->initialised) {return;}

	uint32_t slot = vk->frame_index % vk_frames_in_flight;
	uint32_t image_index = 0;

	vkWaitForFences(vk->device, 1, &vk->in_flight[slot], VK_TRUE, UINT64_MAX);
	vkResetFences(vk->device, 1, &vk->in_flight[slot]);

	VkResult acquired = vkAcquireNextImageKHR(vk->device, vk->swapchain,
	                                          UINT64_MAX, vk->image_available[slot],
	                                          VK_NULL_HANDLE, &image_index);
	if (acquired == VK_ERROR_OUT_OF_DATE_KHR) {
		vk->framebuffer_need_rebuild = true;
		return;
	}
	if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR) {
		fprintf(stderr, "vulkan: acquire failed (%d)\n", (int)acquired);
		return;
	}

	VkCommandBuffer cmd = vk->command_buffers[slot];
	vkResetCommandBuffer(cmd, 0);

	VkCommandBufferBeginInfo begin;
	memset(&begin, 0, sizeof begin);
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	vkBeginCommandBuffer(cmd, &begin);

	VkClearValue clear_color;
	clear_color.color.float32[0] = frame->clear_r;
	clear_color.color.float32[1] = frame->clear_g;
	clear_color.color.float32[2] = frame->clear_b;
	clear_color.color.float32[3] = 1.0f;

	VkClearValue clear_depth;
	clear_depth.depthStencil.depth = 1.0f;
	clear_depth.depthStencil.stencil = 0;

	VkRenderPassBeginInfo rp;
	memset(&rp, 0, sizeof rp);
	rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	rp.renderPass = vk->render_pass;
	rp.framebuffer = vk->framebuffers[image_index];
	rp.renderArea.offset.x = 0;
	rp.renderArea.offset.y = 0;
	rp.renderArea.extent = vk->extent;
	rp.clearValueCount = 2;
	VkClearValue clears[2];
	clears[0] = clear_color;
	clears[1] = clear_depth;
	rp.pClearValues = clears;

	vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);

	if (vk->pipeline != VK_NULL_HANDLE && vk->vertex_mapped) {

		/* upload this frame's scene. The memory is host coherent, so no
		   explicit flush is needed. */
		uint32_t to_copy = vertex_count;
		if (to_copy > vk->vertex_buffer_capacity) {to_copy = vk->vertex_buffer_capacity;}
		memcpy(vk->vertex_mapped, vertices, (size_t)to_copy * sizeof(vk_vertex));

		float view[16], proj[16], view_proj[16];
		float aspect = (float)vk->extent.width / (float)vk->extent.height;
		vk_mat4_view(view, frame->cam_x, frame->cam_y, frame->cam_z,
		             frame->yaw, frame->pitch);
		vk_mat4_perspective(proj, frame->fov_y, aspect,
		                     vk_near_plane, vk_far_plane);
		vk_mat4_mul(view_proj, proj, view);

		/* push constants: mat4, then the horizon row, then the two colours */
		float push[28];
		memcpy(push, view_proj, sizeof view_proj);
		push[16] = frame->horizon_y;
		push[17] = 0.0f;
		push[18] = 0.0f;
		push[19] = 0.0f;
		push[20] = frame->top_r;     push[21] = frame->top_g;
		push[22] = frame->top_b;     push[23] = 0.0f;
		push[24] = frame->horizon_r; push[25] = frame->horizon_g;
		push[26] = frame->horizon_b; push[27] = 0.0f;

		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk->pipeline);

		VkDeviceSize offset = 0;
		vkCmdBindVertexBuffers(cmd, 0, 1, &vk->vertex_buffer, &offset);

		/* the sky sits at the far plane, and the depth test is LESS, so it
		   would never pass against the cleared depth of 1.0. LESS_OR_EQUAL
		   lets it in, and the scene is nearer so it still overwrites. */
		push[17] = 0.0f;   /* mode: sky */
		vkCmdPushConstants(cmd, vk->pipeline_layout,
		                   VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
		                   0, sizeof push, push);
		vkCmdDraw(cmd, 3, 1, 0, 0);

		push[17] = 1.0f;   /* mode: scene */
		vkCmdPushConstants(cmd, vk->pipeline_layout,
		                   VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
		                   0, sizeof push, push);

		/* The scene is vertices 3 .. hud_first, NOT 3 .. to_copy. When a HUD
		   is appended to the same buffer, drawing to_copy-3 would run the
		   scene draw straight through the HUD range and project the panel as
		   world geometry, then draw part of the scene again on top of it.
		   Stopping at hud_first keeps the two ranges disjoint, which is what
		   the caller promised by handing us both. */
		/* The scene ends where the ghost begins if there is a ghost, and
		   where the HUD begins if there is not. Using the HUD boundary
		   unconditionally made the scene draw swallow the ghost range, so the
		   preview was drawn twice: once opaque as part of the scene and again
		   translucent on top of itself. */
		uint32_t scene_end = to_copy;
		if (ghost_vertex_count > 0 && ghost_first_vertex > 0) {
			scene_end = ghost_first_vertex;
		} else if (hud_first_vertex > 0) {
			scene_end = hud_first_vertex;
		}
		if (scene_end > 3) {
			vkCmdDraw(cmd, scene_end - 3, 1, 3, 0);
		}

		/* The placement ghost. Drawn after the scene so it blends over the
		   terrain it is previewing on, and before the HUD so the panel stays
		   opaque and readable on top of it. */
		if (ghost_vertex_count > 0) {
			push[17] = 3.0f;   /* mode: ghost */
			push[18] = ghost_alpha;
			vkCmdPushConstants(cmd, vk->pipeline_layout,
			                   VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
			                   0, sizeof push, push);
			vkCmdDraw(cmd, ghost_vertex_count, 1, ghost_first_vertex, 0);
		}

		/* the HUD, already in clip space, drawn last so it is on top */
		if (hud_vertex_count > 0) {
			push[17] = 2.0f;   /* mode: hud */
			vkCmdPushConstants(cmd, vk->pipeline_layout,
			                   VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
			                   0, sizeof push, push);
			vkCmdDraw(cmd, hud_vertex_count, 1, hud_first_vertex, 0);
		}
	}

	vkCmdEndRenderPass(cmd);
	VK_CHECK_VOID(vkEndCommandBuffer(cmd));

	/* a named local, rather than a compound literal, for the stage array */
	VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;

	VkSubmitInfo submit;
	memset(&submit, 0, sizeof submit);
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.waitSemaphoreCount = 1;
	submit.pWaitSemaphores = &vk->image_available[slot];
	submit.pWaitDstStageMask = &wait_stage;
	submit.commandBufferCount = 1;
	submit.pCommandBuffers = &cmd;
	submit.signalSemaphoreCount = 1;
	submit.pSignalSemaphores = &vk->render_finished[slot];

	VkFence fences[1] = {vk->in_flight[slot]};
	VK_CHECK_VOID(vkQueueSubmit(vk->queue, 1, &submit, fences[0]));

	VkPresentInfoKHR present;
	memset(&present, 0, sizeof present);
	present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
	present.waitSemaphoreCount = 1;
	present.pWaitSemaphores = &vk->render_finished[slot];
	present.swapchainCount = 1;
	present.pSwapchains = &vk->swapchain;
	present.pImageIndices = &image_index;

	VkResult presented = vkQueuePresentKHR(vk->queue, &present);
	if (presented == VK_ERROR_OUT_OF_DATE_KHR || presented == VK_SUBOPTIMAL_KHR) {
		vk->framebuffer_need_rebuild = true;
	}

	vk->frame_index++;
}

static void vk_shutdown(vk_context *vk) {

	if (vk->device != VK_NULL_HANDLE) {
		vkDeviceWaitIdle(vk->device);
	}

	for (uint32_t i = 0; i < vk_frames_in_flight; ++i) {
		if (vk->in_flight[i])         {vkDestroyFence(vk->device, vk->in_flight[i], NULL);}
		if (vk->image_available[i])   {vkDestroySemaphore(vk->device, vk->image_available[i], NULL);}
		if (vk->render_finished[i])   {vkDestroySemaphore(vk->device, vk->render_finished[i], NULL);}
	}
	if (vk->command_pool)   {vkDestroyCommandPool(vk->device, vk->command_pool, NULL);}
	for (uint32_t i = 0; i < vk_max_swapchain_images; ++i) {
		if (vk->framebuffers[i]) {vkDestroyFramebuffer(vk->device, vk->framebuffers[i], NULL);}
		if (vk->color_image_views[i]) {vkDestroyImageView(vk->device, vk->color_image_views[i], NULL);}
	}
	if (vk->depth_image_view) {vkDestroyImageView(vk->device, vk->depth_image_view, NULL);}
	if (vk->depth_image)      {vkDestroyImage(vk->device, vk->depth_image, NULL);}
	if (vk->depth_image_memory){vkFreeMemory(vk->device, vk->depth_image_memory, NULL);}
	if (vk->render_pass)      {vkDestroyRenderPass(vk->device, vk->render_pass, NULL);}
	if (vk->swapchain)        {vkDestroySwapchainKHR(vk->device, vk->swapchain, NULL);}

	/* Pipelines and buffers are device children, so they have to go before
	   the device does. The validation layer flags VUID-vkDestroyDevice-
	   device-05137 for each one left alive, which is how this was found. */
	if (vk->vertex_buffer)        {vkDestroyBuffer(vk->device, vk->vertex_buffer, NULL);}
	if (vk->vertex_buffer_memory) {vkFreeMemory(vk->device, vk->vertex_buffer_memory, NULL);}
	if (vk->pipeline)             {vkDestroyPipeline(vk->device, vk->pipeline, NULL);}
	if (vk->pipeline_layout)      {vkDestroyPipelineLayout(vk->device, vk->pipeline_layout, NULL);}

	if (vk->device)     {vkDestroyDevice(vk->device, NULL);}
	if (vk->surface)    {vkDestroySurfaceKHR(vk->instance, vk->surface, NULL);}
	if (vk->instance)   {vkDestroyInstance(vk->instance, NULL);}

	memset(vk, 0, sizeof *vk);
}
