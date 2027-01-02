// Single-TU Linux Vulkan 1.3 renderer + eventfd waker (`thread: Any` per FFI-7).
// Admitted by FFI-3:
// - Every internal helper is `static`; only `hling_*` functions are STB_GLOBAL.
// - Links ONLY the 6 bootstrap entries in `vulkan.symbols` (`libvulkan.so.1`) + glibc base list.
// - Resolves all Vulkan 1.3 core + VK_KHR_swapchain + VK_KHR_wayland_surface commands via
//   vkGetInstanceProcAddr / vkGetDeviceProcAddr.
// - Implements:
//   * VK_KHR_swapchain + D32_SFLOAT depth buffer + 2-frame fence/semaphore pacing
//   * Vulkan 1.3 dynamic rendering (vkCmdBeginRendering) + sync2 (vkCmdPipelineBarrier2)
//   * Two pipelines: early-Z opaque pre-pass (depth write, no blend) + premultiplied alpha pass
//   * Persistently mapped host-visible SSBOs for 128 B Instance stream (binding 0)
//     and Windfoil Rgba32Uint OutlineStore (binding 1)

#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../native/instance_runs.h"
#include "../../hosts/frame_trace.h"
#include "hling_abi.h"
#include "shader_spv_embedded.h"

HIRSEL_ABI_TEXT

// ============================================================================
// Frozen Vulkan 1.3 C ABI declarations (libvulkan.so.1)
// ============================================================================

typedef int32_t  VkResult;
typedef uint32_t VkBool32;
typedef uint32_t VkFlags;
typedef uint64_t VkFlags64;
typedef uint64_t VkDeviceSize;
typedef void    *VkInstance;
typedef void    *VkPhysicalDevice;
typedef void    *VkDevice;
typedef void    *VkQueue;
typedef void    *VkCommandBuffer;
typedef uint64_t VkSurfaceKHR;
typedef uint64_t VkSwapchainKHR;
typedef uint64_t VkImage;
typedef uint64_t VkImageView;
typedef uint64_t VkBuffer;
typedef uint64_t VkDeviceMemory;
typedef uint64_t VkShaderModule;
typedef uint64_t VkDescriptorSetLayout;
typedef uint64_t VkDescriptorPool;
typedef uint64_t VkDescriptorSet;
typedef uint64_t VkPipelineLayout;
typedef uint64_t VkPipeline;
typedef uint64_t VkPipelineCache;
typedef uint64_t VkCommandPool;
typedef uint64_t VkSemaphore;
typedef uint64_t VkFence;
typedef uint64_t VkQueryPool;
typedef uint64_t VkSampler;
typedef void   (*PFN_vkVoidFunction)(void);

#define VK_TRUE  1u
#define VK_FALSE 0u
#define VK_SUCCESS 0
#define VK_SUBOPTIMAL_KHR 1000001003
#define VK_ERROR_OUT_OF_DATE_KHR (-1000001004)
#define VK_ERROR_SURFACE_LOST_KHR (-1000000000)
#define VK_ERROR_DEVICE_LOST (-4)
#define VK_ERROR_INITIALIZATION_FAILED (-3)
#define VK_ERROR_OUT_OF_DEVICE_MEMORY (-2)
#define VK_ERROR_OUT_OF_HOST_MEMORY (-1)
#define VK_NOT_READY 1
#define VK_TIMEOUT 2
#define VK_WHOLE_SIZE (~0ULL)
#define VK_QUEUE_FAMILY_IGNORED (~0U)
#define VK_MAKE_API_VERSION(v, maj, min, pat) ((((uint32_t)(v)) << 29) | (((uint32_t)(maj)) << 22) | (((uint32_t)(min)) << 12) | ((uint32_t)(pat)))

// Structure types
#define VK_STRUCTURE_TYPE_APPLICATION_INFO                         0u
#define VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO                     1u
#define VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO                 2u
#define VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO                       3u
#define VK_STRUCTURE_TYPE_SUBMIT_INFO                              4u
#define VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO                     5u
#define VK_STRUCTURE_TYPE_FENCE_CREATE_INFO                        8u
#define VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO                   11u
#define VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO                1000184000u
#define VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2              1000059001u
#define VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES         1000196000u
#define VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO                    9u
#define VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO                       12u
#define VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO                        14u
#define VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO                   15u
#define VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO                16u
#define VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO        18u
#define VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO  19u
#define VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO 20u
#define VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO      22u
#define VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO 23u
#define VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO   24u
#define VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO 25u
#define VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO   26u
#define VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO       27u
#define VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO            28u
#define VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO              30u
#define VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO                      31u
#define VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO        32u
#define VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO              33u
#define VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO             34u
#define VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET                     35u
#define VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO                 39u
#define VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO             40u
#define VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO                42u
#define VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES      53u
#define VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR                1000001000u
#define VK_STRUCTURE_TYPE_PRESENT_INFO_KHR                         1000001001u
#define VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR          1000006000u
#define VK_STRUCTURE_TYPE_RENDERING_INFO                           1000044000u
#define VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO                1000044001u
#define VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO           1000044002u
#define VK_STRUCTURE_TYPE_DEPENDENCY_INFO                          1000314003u
#define VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2                   1000314002u

// Formats, layouts, stages, usage flags
#define VK_FORMAT_R8G8B8A8_UNORM 37u
#define VK_FORMAT_B8G8R8A8_UNORM 44u
#define VK_FORMAT_B8G8R8A8_SRGB  50u
#define VK_FORMAT_D32_SFLOAT     126u
#define VK_IMAGE_LAYOUT_UNDEFINED                        0u
#define VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL         2u
#define VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL 3u
#define VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL         5u
#define VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL             6u
#define VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL             7u
#define VK_IMAGE_LAYOUT_PRESENT_SRC_KHR                  1000001002u
#define VK_IMAGE_ASPECT_COLOR_BIT 0x00000001u
#define VK_IMAGE_ASPECT_DEPTH_BIT 0x00000002u
#define VK_IMAGE_TYPE_2D 1u
#define VK_IMAGE_VIEW_TYPE_2D 1u
#define VK_IMAGE_TILING_OPTIMAL 0u
#define VK_IMAGE_USAGE_TRANSFER_SRC_BIT             0x00000001u
#define VK_IMAGE_USAGE_TRANSFER_DST_BIT             0x00000002u
#define VK_IMAGE_USAGE_SAMPLED_BIT                  0x00000004u
#define VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT         0x00000010u
#define VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT 0x00000020u
#define VK_BUFFER_USAGE_TRANSFER_DST_BIT            0x00000002u
#define VK_BUFFER_USAGE_STORAGE_BUFFER_BIT          0x00000020u
#define VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT         0x00000001u
#define VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT         0x00000002u
#define VK_MEMORY_PROPERTY_HOST_COHERENT_BIT        0x00000004u
#define VK_SHARING_MODE_EXCLUSIVE 0u
#define VK_SAMPLE_COUNT_1_BIT 1u
#define VK_QUEUE_GRAPHICS_BIT 1u
#define VK_SHADER_STAGE_VERTEX_BIT   0x00000001u
#define VK_SHADER_STAGE_FRAGMENT_BIT 0x00000010u
#define VK_DESCRIPTOR_TYPE_SAMPLER        0u
#define VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE  2u
#define VK_DESCRIPTOR_TYPE_STORAGE_BUFFER 7u
#define VK_FILTER_NEAREST                 0u
#define VK_SAMPLER_MIPMAP_MODE_NEAREST    0u
#define VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE 2u
#define VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST  3u
#define VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP 4u
#define VK_POLYGON_MODE_FILL 0u
#define VK_CULL_MODE_NONE 0u
#define VK_FRONT_FACE_CLOCKWISE 1u
#define VK_COMPARE_OP_LESS 1u
#define VK_COMPARE_OP_LESS_OR_EQUAL 3u
#define VK_BLEND_FACTOR_ONE 1u
#define VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA 7u
#define VK_BLEND_OP_ADD 0u
#define VK_DYNAMIC_STATE_VIEWPORT 0u
#define VK_DYNAMIC_STATE_SCISSOR  1u
#define VK_PIPELINE_BIND_POINT_GRAPHICS 0u
#define VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT 0x00000002u
#define VK_COMMAND_BUFFER_LEVEL_PRIMARY 0u
#define VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT 0x00000001u
#define VK_FENCE_CREATE_SIGNALED_BIT 0x00000001u
#define VK_ATTACHMENT_LOAD_OP_LOAD  0u
#define VK_ATTACHMENT_LOAD_OP_CLEAR 1u
#define VK_ATTACHMENT_STORE_OP_STORE 0u
#define VK_ATTACHMENT_STORE_OP_DONT_CARE 1u
#define VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR          0x00000001u
#define VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR  0x00000002u
#define VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR 0x00000004u
#define VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR         0x00000008u
#define VK_PRESENT_MODE_FIFO_KHR 2u
#define VK_PRESENT_MODE_MAILBOX_KHR 1u
#define VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT 0x00000400u
#define VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT           0x00000080ULL
#define VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT      0x00000100ULL
#define VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT       0x00000200ULL
#define VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT   0x00000400ULL
#define VK_PIPELINE_STAGE_2_TRANSFER_BIT                  0x00001000ULL
#define VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT            0x00002000ULL
#define VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT               0x00000001ULL
#define VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT              0x00010000ULL
#define VK_QUERY_TYPE_TIMESTAMP                           2u
#define VK_QUERY_RESULT_64_BIT                            1u
#define VK_TIME_DOMAIN_DEVICE                             0u
#define VK_TIME_DOMAIN_CLOCK_MONOTONIC                    1u
#define VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT             0x00000080ULL
#define VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT            0x00000100ULL
#define VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT    0x00000400ULL
#define VK_ACCESS_2_TRANSFER_READ_BIT                     0x00000800ULL
#define VK_ACCESS_2_TRANSFER_WRITE_BIT                    0x00001000ULL
#define VK_ACCESS_2_SHADER_SAMPLED_READ_BIT               0x100000000ULL

#define KIND_BACKDROP_BLUR 11u
#define KIND_CARD_FIELD    12u
#define KIND_LAYER         8u
#define KIND_LAYER_END     9u
#define FLAG_OPAQUE 1u // of a record's word 30
#define MAX_LAYER_DEPTH    4u

#include "../../native/backdrop.h"

typedef struct { uint32_t width; uint32_t height; } VkExtent2D;
typedef struct { uint32_t width; uint32_t height; uint32_t depth; } VkExtent3D;
typedef struct { int32_t x; int32_t y; } VkOffset2D;
typedef struct { VkOffset2D offset; VkExtent2D extent; } VkRect2D;
typedef struct { float x; float y; float width; float height; float minDepth; float maxDepth; } VkViewport;

typedef struct {
    uint32_t sType;
    const void *pNext;
    const char *pApplicationName;
    uint32_t applicationVersion;
    const char *pEngineName;
    uint32_t engineVersion;
    uint32_t apiVersion;
} VkApplicationInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    const VkApplicationInfo *pApplicationInfo;
    uint32_t enabledLayerCount;
    const char *const *ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char *const *ppEnabledExtensionNames;
} VkInstanceCreateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    void *display;
    void *surface;
} VkWaylandSurfaceCreateInfoKHR;

typedef struct {
    VkFlags queueFlags;
    uint32_t queueCount;
    uint32_t timestampValidBits;
    VkExtent3D minImageTransferGranularity;
} VkQueueFamilyProperties;

typedef struct {
    VkFlags propertyFlags;
    uint32_t heapIndex;
} VkMemoryType;

typedef struct {
    VkDeviceSize size;
    VkFlags flags;
} VkMemoryHeap;

typedef struct {
    uint32_t memoryTypeCount;
    VkMemoryType memoryTypes[32];
    uint32_t memoryHeapCount;
    VkMemoryHeap memoryHeaps[16];
} VkPhysicalDeviceMemoryProperties;

typedef struct {
    uint32_t sType;
    void *pNext;
    VkBool32 robustImageAccess;
    VkBool32 inlineUniformBlock;
    VkBool32 descriptorBindingInlineUniformBlockUpdateAfterBind;
    VkBool32 pipelineCreationCacheControl;
    VkBool32 privateData;
    VkBool32 shaderDemoteToHelperInvocation;
    VkBool32 shaderTerminateInvocation;
    VkBool32 subgroupSizeControl;
    VkBool32 computeFullSubgroups;
    VkBool32 synchronization2;
    VkBool32 textureCompressionASTC_HDR;
    VkBool32 shaderZeroInitializeWorkgroupMemory;
    VkBool32 dynamicRendering;
    VkBool32 shaderIntegerDotProduct;
    VkBool32 maintenance4;
} VkPhysicalDeviceVulkan13Features;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    uint32_t queueFamilyIndex;
    uint32_t queueCount;
    const float *pQueuePriorities;
} VkDeviceQueueCreateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    uint32_t queueCreateInfoCount;
    const VkDeviceQueueCreateInfo *pQueueCreateInfos;
    uint32_t enabledLayerCount;
    const char *const *ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char *const *ppEnabledExtensionNames;
    const void *pEnabledFeatures;
} VkDeviceCreateInfo;

typedef struct {
    uint32_t minImageCount;
    uint32_t maxImageCount;
    VkExtent2D currentExtent;
    VkExtent2D minImageExtent;
    VkExtent2D maxImageExtent;
    uint32_t maxImageArrayLayers;
    VkFlags supportedTransforms;
    uint32_t currentTransform;
    VkFlags supportedCompositeAlpha;
    VkFlags supportedUsageFlags;
} VkSurfaceCapabilitiesKHR;

typedef struct {
    uint32_t format;
    uint32_t colorSpace;
} VkSurfaceFormatKHR;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    VkSurfaceKHR surface;
    uint32_t minImageCount;
    uint32_t imageFormat;
    uint32_t imageColorSpace;
    VkExtent2D imageExtent;
    uint32_t imageArrayLayers;
    VkFlags imageUsage;
    uint32_t imageSharingMode;
    uint32_t queueFamilyIndexCount;
    const uint32_t *pQueueFamilyIndices;
    uint32_t preTransform;
    uint32_t compositeAlpha;
    uint32_t presentMode;
    VkBool32 clipped;
    VkSwapchainKHR oldSwapchain;
} VkSwapchainCreateInfoKHR;

typedef struct {
    uint32_t r, g, b, a;
} VkComponentMapping;

typedef struct {
    VkFlags aspectMask;
    uint32_t baseMipLevel;
    uint32_t levelCount;
    uint32_t baseArrayLayer;
    uint32_t layerCount;
} VkImageSubresourceRange;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    uint32_t imageType;
    uint32_t format;
    VkExtent3D extent;
    uint32_t mipLevels;
    uint32_t arrayLayers;
    uint32_t samples;
    uint32_t tiling;
    VkFlags usage;
    uint32_t sharingMode;
    uint32_t queueFamilyIndexCount;
    const uint32_t *pQueueFamilyIndices;
    uint32_t initialLayout;
} VkImageCreateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    VkImage image;
    uint32_t viewType;
    uint32_t format;
    VkComponentMapping components;
    VkImageSubresourceRange subresourceRange;
} VkImageViewCreateInfo;

typedef struct {
    VkDeviceSize size;
    VkDeviceSize alignment;
    uint32_t memoryTypeBits;
} VkMemoryRequirements;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkDeviceSize allocationSize;
    uint32_t memoryTypeIndex;
} VkMemoryAllocateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    VkDeviceSize size;
    VkFlags usage;
    uint32_t sharingMode;
    uint32_t queueFamilyIndexCount;
    const uint32_t *pQueueFamilyIndices;
} VkBufferCreateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    size_t codeSize;
    const uint32_t *pCode;
} VkShaderModuleCreateInfo;

typedef struct {
    uint32_t binding;
    uint32_t descriptorType;
    uint32_t descriptorCount;
    VkFlags stageFlags;
    const void *pImmutableSamplers;
} VkDescriptorSetLayoutBinding;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    uint32_t bindingCount;
    const VkDescriptorSetLayoutBinding *pBindings;
} VkDescriptorSetLayoutCreateInfo;

typedef struct {
    uint32_t type;
    uint32_t descriptorCount;
} VkDescriptorPoolSize;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    uint32_t maxSets;
    uint32_t poolSizeCount;
    const VkDescriptorPoolSize *pPoolSizes;
} VkDescriptorPoolCreateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkDescriptorPool descriptorPool;
    uint32_t descriptorSetCount;
    const VkDescriptorSetLayout *pSetLayouts;
} VkDescriptorSetAllocateInfo;

typedef struct {
    VkBuffer buffer;
    VkDeviceSize offset;
    VkDeviceSize range;
} VkDescriptorBufferInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkDescriptorSet dstSet;
    uint32_t dstBinding;
    uint32_t dstArrayElement;
    uint32_t descriptorCount;
    uint32_t descriptorType;
    const void *pImageInfo;
    const VkDescriptorBufferInfo *pBufferInfo;
    const void *pTexelBufferView;
} VkWriteDescriptorSet;

typedef struct {
    VkFlags stageFlags;
    uint32_t offset;
    uint32_t size;
} VkPushConstantRange;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    uint32_t setLayoutCount;
    const VkDescriptorSetLayout *pSetLayouts;
    uint32_t pushConstantRangeCount;
    const VkPushConstantRange *pPushConstantRanges;
} VkPipelineLayoutCreateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    uint32_t stage;
    VkShaderModule module;
    const char *pName;
    const void *pSpecializationInfo;
} VkPipelineShaderStageCreateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    uint32_t vertexBindingDescriptionCount;
    const void *pVertexBindingDescriptions;
    uint32_t vertexAttributeDescriptionCount;
    const void *pVertexAttributeDescriptions;
} VkPipelineVertexInputStateCreateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    uint32_t topology;
    VkBool32 primitiveRestartEnable;
} VkPipelineInputAssemblyStateCreateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    uint32_t viewportCount;
    const VkViewport *pViewports;
    uint32_t scissorCount;
    const VkRect2D *pScissors;
} VkPipelineViewportStateCreateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    VkBool32 depthClampEnable;
    VkBool32 rasterizerDiscardEnable;
    uint32_t polygonMode;
    VkFlags cullMode;
    uint32_t frontFace;
    VkBool32 depthBiasEnable;
    float depthBiasConstantFactor;
    float depthBiasClamp;
    float depthBiasSlopeFactor;
    float lineWidth;
} VkPipelineRasterizationStateCreateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    uint32_t rasterizationSamples;
    VkBool32 sampleShadingEnable;
    float minSampleShading;
    const uint32_t *pSampleMask;
    VkBool32 alphaToCoverageEnable;
    VkBool32 alphaToOneEnable;
} VkPipelineMultisampleStateCreateInfo;

typedef struct {
    uint32_t failOp, passOp, depthFailOp, compareOp, compareMask, writeMask, reference;
} VkStencilOpState;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    VkBool32 depthTestEnable;
    VkBool32 depthWriteEnable;
    uint32_t depthCompareOp;
    VkBool32 depthBoundsTestEnable;
    VkBool32 stencilTestEnable;
    VkStencilOpState front;
    VkStencilOpState back;
    float minDepthBounds;
    float maxDepthBounds;
} VkPipelineDepthStencilStateCreateInfo;

typedef struct {
    VkBool32 blendEnable;
    uint32_t srcColorBlendFactor;
    uint32_t dstColorBlendFactor;
    uint32_t colorBlendOp;
    uint32_t srcAlphaBlendFactor;
    uint32_t dstAlphaBlendFactor;
    uint32_t alphaBlendOp;
    VkFlags colorWriteMask;
} VkPipelineColorBlendAttachmentState;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    VkBool32 logicOpEnable;
    uint32_t logicOp;
    uint32_t attachmentCount;
    const VkPipelineColorBlendAttachmentState *pAttachments;
    float blendConstants[4];
} VkPipelineColorBlendStateCreateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    uint32_t dynamicStateCount;
    const uint32_t *pDynamicStates;
} VkPipelineDynamicStateCreateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    uint32_t viewMask;
    uint32_t colorAttachmentCount;
    const uint32_t *pColorAttachmentFormats;
    uint32_t depthAttachmentFormat;
    uint32_t stencilAttachmentFormat;
} VkPipelineRenderingCreateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    uint32_t stageCount;
    const VkPipelineShaderStageCreateInfo *pStages;
    const VkPipelineVertexInputStateCreateInfo *pVertexInputState;
    const VkPipelineInputAssemblyStateCreateInfo *pInputAssemblyState;
    const void *pTessellationState;
    const VkPipelineViewportStateCreateInfo *pViewportState;
    const VkPipelineRasterizationStateCreateInfo *pRasterizationState;
    const VkPipelineMultisampleStateCreateInfo *pMultisampleState;
    const VkPipelineDepthStencilStateCreateInfo *pDepthStencilState;
    const VkPipelineColorBlendStateCreateInfo *pColorBlendState;
    const VkPipelineDynamicStateCreateInfo *pDynamicState;
    VkPipelineLayout layout;
    uint64_t renderPass;
    uint32_t subpass;
    VkPipeline basePipelineHandle;
    int32_t basePipelineIndex;
} VkGraphicsPipelineCreateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    uint32_t queueFamilyIndex;
} VkCommandPoolCreateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkCommandPool commandPool;
    uint32_t level;
    uint32_t commandBufferCount;
} VkCommandBufferAllocateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    const void *pInheritanceInfo;
} VkCommandBufferBeginInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
} VkSemaphoreCreateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
} VkFenceCreateInfo;

typedef union {
    float float32[4];
    int32_t int32[4];
    uint32_t uint32[4];
    struct { float depth; uint32_t stencil; } depthStencil;
} VkClearValue;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkImageView imageView;
    uint32_t imageLayout;
    uint32_t resolveMode;
    VkImageView resolveImageView;
    uint32_t resolveImageLayout;
    uint32_t loadOp;
    uint32_t storeOp;
    VkClearValue clearValue;
} VkRenderingAttachmentInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    VkRect2D renderArea;
    uint32_t layerCount;
    uint32_t viewMask;
    uint32_t colorAttachmentCount;
    const VkRenderingAttachmentInfo *pColorAttachments;
    const VkRenderingAttachmentInfo *pDepthAttachment;
    const VkRenderingAttachmentInfo *pStencilAttachment;
} VkRenderingInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags64 srcStageMask;
    VkFlags64 srcAccessMask;
    VkFlags64 dstStageMask;
    VkFlags64 dstAccessMask;
    uint32_t oldLayout;
    uint32_t newLayout;
    uint32_t srcQueueFamilyIndex;
    uint32_t dstQueueFamilyIndex;
    VkImage image;
    VkImageSubresourceRange subresourceRange;
} VkImageMemoryBarrier2;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags dependencyFlags;
    uint32_t memoryBarrierCount;
    const void *pMemoryBarriers;
    uint32_t bufferMemoryBarrierCount;
    const void *pBufferMemoryBarriers;
    uint32_t imageMemoryBarrierCount;
    const VkImageMemoryBarrier2 *pImageMemoryBarriers;
} VkDependencyInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    uint32_t waitSemaphoreCount;
    const VkSemaphore *pWaitSemaphores;
    const VkFlags *pWaitDstStageMask;
    uint32_t commandBufferCount;
    const VkCommandBuffer *pCommandBuffers;
    uint32_t signalSemaphoreCount;
    const VkSemaphore *pSignalSemaphores;
} VkSubmitInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    uint32_t waitSemaphoreCount;
    const VkSemaphore *pWaitSemaphores;
    uint32_t swapchainCount;
    const VkSwapchainKHR *pSwapchains;
    const uint32_t *pImageIndices;
    VkResult *pResults;
} VkPresentInfoKHR;

typedef struct {
    uint32_t instances, outlines, images;
    float viewport_w, viewport_h, scale_factor;
    uint32_t reverse_base;
} PushGlobals;

_Static_assert(sizeof(PushGlobals) == 28, "scene_vulkan push layout");

// Imported directly from libvulkan.so.1 (vulkan.symbols)
extern VkResult vkCreateInstance(const VkInstanceCreateInfo *, const void *, VkInstance *);
extern PFN_vkVoidFunction vkGetInstanceProcAddr(VkInstance, const char *);
extern PFN_vkVoidFunction vkGetDeviceProcAddr(VkDevice, const char *);

// Instance function pointers
typedef void (*PFN_vkDestroyInstance)(VkInstance, const void *);
typedef VkResult (*PFN_vkEnumeratePhysicalDevices)(VkInstance, uint32_t *, VkPhysicalDevice *);
typedef void (*PFN_vkGetPhysicalDeviceQueueFamilyProperties)(VkPhysicalDevice, uint32_t *, VkQueueFamilyProperties *);
typedef void (*PFN_vkGetPhysicalDeviceMemoryProperties)(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties *);
typedef VkResult (*PFN_vkCreateWaylandSurfaceKHR)(VkInstance, const VkWaylandSurfaceCreateInfoKHR *, const void *, VkSurfaceKHR *);
typedef void (*PFN_vkDestroySurfaceKHR)(VkInstance, VkSurfaceKHR, const void *);
typedef VkResult (*PFN_vkGetPhysicalDeviceSurfaceSupportKHR)(VkPhysicalDevice, uint32_t, VkSurfaceKHR, VkBool32 *);
typedef VkResult (*PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)(VkPhysicalDevice, VkSurfaceKHR, VkSurfaceCapabilitiesKHR *);
typedef VkResult (*PFN_vkGetPhysicalDeviceSurfaceFormatsKHR)(VkPhysicalDevice, VkSurfaceKHR, uint32_t *, VkSurfaceFormatKHR *);
typedef VkResult (*PFN_vkGetPhysicalDeviceSurfacePresentModesKHR)(VkPhysicalDevice, VkSurfaceKHR, uint32_t *, uint32_t *);
typedef VkResult (*PFN_vkCreateDevice)(VkPhysicalDevice, const VkDeviceCreateInfo *, const void *, VkDevice *);

// Device function pointers
typedef void (*PFN_vkDestroyDevice)(VkDevice, const void *);
typedef void (*PFN_vkGetDeviceQueue)(VkDevice, uint32_t, uint32_t, VkQueue *);
typedef VkResult (*PFN_vkDeviceWaitIdle)(VkDevice);
typedef VkResult (*PFN_vkCreateSwapchainKHR)(VkDevice, const VkSwapchainCreateInfoKHR *, const void *, VkSwapchainKHR *);
typedef void (*PFN_vkDestroySwapchainKHR)(VkDevice, VkSwapchainKHR, const void *);
typedef VkResult (*PFN_vkGetSwapchainImagesKHR)(VkDevice, VkSwapchainKHR, uint32_t *, VkImage *);
typedef VkResult (*PFN_vkAcquireNextImageKHR)(VkDevice, VkSwapchainKHR, uint64_t, VkSemaphore, VkFence, uint32_t *);
typedef VkResult (*PFN_vkQueuePresentKHR)(VkQueue, const VkPresentInfoKHR *);
typedef VkResult (*PFN_vkCreateImage)(VkDevice, const VkImageCreateInfo *, const void *, VkImage *);
typedef void (*PFN_vkDestroyImage)(VkDevice, VkImage, const void *);
typedef void (*PFN_vkGetImageMemoryRequirements)(VkDevice, VkImage, VkMemoryRequirements *);
typedef VkResult (*PFN_vkBindImageMemory)(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize);
typedef VkResult (*PFN_vkCreateImageView)(VkDevice, const VkImageViewCreateInfo *, const void *, VkImageView *);
typedef void (*PFN_vkDestroyImageView)(VkDevice, VkImageView, const void *);
typedef VkResult (*PFN_vkCreateBuffer)(VkDevice, const VkBufferCreateInfo *, const void *, VkBuffer *);
typedef void (*PFN_vkDestroyBuffer)(VkDevice, VkBuffer, const void *);
typedef void (*PFN_vkGetBufferMemoryRequirements)(VkDevice, VkBuffer, VkMemoryRequirements *);
typedef VkResult (*PFN_vkBindBufferMemory)(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize);
typedef VkResult (*PFN_vkAllocateMemory)(VkDevice, const VkMemoryAllocateInfo *, const void *, VkDeviceMemory *);
typedef void (*PFN_vkFreeMemory)(VkDevice, VkDeviceMemory, const void *);
typedef VkResult (*PFN_vkMapMemory)(VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize, VkFlags, void **);
typedef void (*PFN_vkUnmapMemory)(VkDevice, VkDeviceMemory);
typedef VkResult (*PFN_vkCreateShaderModule)(VkDevice, const VkShaderModuleCreateInfo *, const void *, VkShaderModule *);
typedef void (*PFN_vkDestroyShaderModule)(VkDevice, VkShaderModule, const void *);
typedef VkResult (*PFN_vkCreateDescriptorSetLayout)(VkDevice, const VkDescriptorSetLayoutCreateInfo *, const void *, VkDescriptorSetLayout *);
typedef void (*PFN_vkDestroyDescriptorSetLayout)(VkDevice, VkDescriptorSetLayout, const void *);
typedef VkResult (*PFN_vkCreateDescriptorPool)(VkDevice, const VkDescriptorPoolCreateInfo *, const void *, VkDescriptorPool *);
typedef void (*PFN_vkDestroyDescriptorPool)(VkDevice, VkDescriptorPool, const void *);
typedef VkResult (*PFN_vkAllocateDescriptorSets)(VkDevice, const VkDescriptorSetAllocateInfo *, VkDescriptorSet *);
typedef void (*PFN_vkUpdateDescriptorSets)(VkDevice, uint32_t, const VkWriteDescriptorSet *, uint32_t, const void *);
typedef VkResult (*PFN_vkCreatePipelineLayout)(VkDevice, const VkPipelineLayoutCreateInfo *, const void *, VkPipelineLayout *);
typedef void (*PFN_vkDestroyPipelineLayout)(VkDevice, VkPipelineLayout, const void *);
typedef VkResult (*PFN_vkCreateGraphicsPipelines)(VkDevice, VkPipelineCache, uint32_t, const VkGraphicsPipelineCreateInfo *, const void *, VkPipeline *);
typedef void (*PFN_vkDestroyPipeline)(VkDevice, VkPipeline, const void *);
typedef VkResult (*PFN_vkCreateCommandPool)(VkDevice, const VkCommandPoolCreateInfo *, const void *, VkCommandPool *);
typedef void (*PFN_vkDestroyCommandPool)(VkDevice, VkCommandPool, const void *);
typedef VkResult (*PFN_vkAllocateCommandBuffers)(VkDevice, const VkCommandBufferAllocateInfo *, VkCommandBuffer *);
typedef VkResult (*PFN_vkBeginCommandBuffer)(VkCommandBuffer, const VkCommandBufferBeginInfo *);
typedef VkResult (*PFN_vkEndCommandBuffer)(VkCommandBuffer);
typedef VkResult (*PFN_vkCreateSemaphore)(VkDevice, const VkSemaphoreCreateInfo *, const void *, VkSemaphore *);
typedef void (*PFN_vkDestroySemaphore)(VkDevice, VkSemaphore, const void *);
typedef VkResult (*PFN_vkCreateFence)(VkDevice, const VkFenceCreateInfo *, const void *, VkFence *);
typedef void (*PFN_vkDestroyFence)(VkDevice, VkFence, const void *);
typedef VkResult (*PFN_vkWaitForFences)(VkDevice, uint32_t, const VkFence *, VkBool32, uint64_t);
typedef VkResult (*PFN_vkResetFences)(VkDevice, uint32_t, const VkFence *);
typedef VkResult (*PFN_vkQueueSubmit)(VkQueue, uint32_t, const VkSubmitInfo *, VkFence);
typedef void (*PFN_vkCmdPipelineBarrier2)(VkCommandBuffer, const VkDependencyInfo *);
typedef void (*PFN_vkCmdBeginRendering)(VkCommandBuffer, const VkRenderingInfo *);
typedef void (*PFN_vkCmdEndRendering)(VkCommandBuffer);
typedef void (*PFN_vkCmdBindPipeline)(VkCommandBuffer, uint32_t, VkPipeline);
typedef void (*PFN_vkCmdBindDescriptorSets)(VkCommandBuffer, uint32_t, VkPipelineLayout, uint32_t, uint32_t, const VkDescriptorSet *, uint32_t, const uint32_t *);
typedef void (*PFN_vkCmdPushConstants)(VkCommandBuffer, VkPipelineLayout, VkFlags, uint32_t, uint32_t, const void *);
typedef void (*PFN_vkCmdSetViewport)(VkCommandBuffer, uint32_t, uint32_t, const VkViewport *);
typedef void (*PFN_vkCmdSetScissor)(VkCommandBuffer, uint32_t, uint32_t, const VkRect2D *);
typedef struct {
    uint32_t aspectMask;
    uint32_t mipLevel;
    uint32_t baseArrayLayer;
    uint32_t layerCount;
} VkImageSubresourceLayers;

typedef struct {
    int32_t x, y, z;
} VkOffset3D;

typedef struct {
    VkDeviceSize bufferOffset;
    uint32_t bufferRowLength;
    uint32_t bufferImageHeight;
    VkImageSubresourceLayers imageSubresource;
    VkOffset3D imageOffset;
    VkExtent3D imageExtent;
} VkBufferImageCopy;

typedef struct {
    VkSampler sampler;
    VkImageView imageView;
    uint32_t imageLayout;
} VkDescriptorImageInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    uint32_t magFilter;
    uint32_t minFilter;
    uint32_t mipmapMode;
    uint32_t addressModeU;
    uint32_t addressModeV;
    uint32_t addressModeW;
    float mipLodBias;
    VkBool32 anisotropyEnable;
    float maxAnisotropy;
    VkBool32 compareEnable;
    uint32_t compareOp;
    float minLod;
    float maxLod;
    uint32_t borderColor;
    VkBool32 unnormalizedCoordinates;
} VkSamplerCreateInfo;

typedef struct {
    VkImageSubresourceLayers srcSubresource;
    VkOffset3D srcOffset;
    VkImageSubresourceLayers dstSubresource;
    VkOffset3D dstOffset;
    VkExtent3D extent;
} VkImageCopy;

typedef struct {
    uint32_t src, taps;
    float src_w, src_h;
    float rect[4];
    float radii[4];
    float origin_x, origin_y;
    float scale, opacity;
    uint32_t mode;
    uint32_t inset;
    uint32_t clip_flags;
    uint32_t radius;
    float clip[4];
} PostParams;

_Static_assert(sizeof(PostParams) == 96, "post_vulkan push layout");

typedef VkResult (*PFN_vkCreateSampler)(VkDevice, const VkSamplerCreateInfo *, const void *, VkSampler *);
typedef void (*PFN_vkDestroySampler)(VkDevice, VkSampler, const void *);
typedef void (*PFN_vkCmdDraw)(VkCommandBuffer, uint32_t, uint32_t, uint32_t, uint32_t);
typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    uint32_t queryType;
    uint32_t queryCount;
    VkFlags pipelineStatistics;
} VkQueryPoolCreateInfo;

typedef struct {
    uint32_t sType;
    const void *pNext;
    uint32_t timeDomain;
} VkCalibratedTimestampInfo;

typedef struct {
    char extensionName[256];
    uint32_t specVersion;
} VkExtensionProperties;

// Only what is read has a name.
typedef struct {
    uint32_t ids[5];
    char deviceName[256];
    uint32_t before[111];
    float timestampPeriod;
    uint32_t after[25];
} VkPhysicalDeviceProperties;
_Static_assert(sizeof(VkPhysicalDeviceProperties) == 824, "layout of VkPhysicalDeviceProperties");

typedef VkResult (*PFN_vkGetFenceStatus)(VkDevice, VkFence);
typedef VkResult (*PFN_vkCreateQueryPool)(VkDevice, const VkQueryPoolCreateInfo *, const void *, VkQueryPool *);
typedef void (*PFN_vkDestroyQueryPool)(VkDevice, VkQueryPool, const void *);
typedef VkResult (*PFN_vkGetQueryPoolResults)(VkDevice, VkQueryPool, uint32_t, uint32_t, size_t, void *, VkDeviceSize, VkFlags);
typedef void (*PFN_vkCmdResetQueryPool)(VkCommandBuffer, VkQueryPool, uint32_t, uint32_t);
typedef void (*PFN_vkCmdWriteTimestamp2)(VkCommandBuffer, uint64_t, VkQueryPool, uint32_t);
typedef VkResult (*PFN_vkGetCalibratedTimestamps)(VkDevice, uint32_t, const VkCalibratedTimestampInfo *, uint64_t *, uint64_t *);
typedef VkResult (*PFN_vkGetPhysicalDeviceCalibrateableTimeDomains)(VkPhysicalDevice, uint32_t *, uint32_t *);
typedef VkResult (*PFN_vkEnumerateDeviceExtensionProperties)(VkPhysicalDevice, const char *, uint32_t *, VkExtensionProperties *);
typedef void (*PFN_vkGetPhysicalDeviceProperties)(VkPhysicalDevice, VkPhysicalDeviceProperties *);

typedef struct {
    uint32_t sType;
    void *pNext;
    VkPhysicalDeviceProperties properties;
} VkPhysicalDeviceProperties2;
typedef struct {
    uint32_t sType;
    void *pNext;
    uint32_t driverID;
    char driverName[256];
    char driverInfo[256];
    uint8_t conformanceVersion[4];
} VkPhysicalDeviceDriverProperties;
typedef void (*PFN_vkGetPhysicalDeviceProperties2)(VkPhysicalDevice, VkPhysicalDeviceProperties2 *);

typedef void (*PFN_vkCmdCopyImage)(VkCommandBuffer, VkImage, uint32_t, VkImage, uint32_t, uint32_t, const VkImageCopy *);
typedef void (*PFN_vkCmdCopyImageToBuffer)(VkCommandBuffer, VkImage, uint32_t, VkBuffer, uint32_t, const VkBufferImageCopy *);

// ============================================================================
// Renderer state
// ============================================================================

#define MAX_FRAMES_IN_FLIGHT 2u
#define MAX_SWAPCHAIN_IMAGES 16u
#define ACQUIRE_TIMEOUT_NS 100000000ull
// Surfaces or devices lost without a frame shown in between before giving up.
#define MAX_LOSSES 3u

// What `hling_submit_frame` says happened to the frame.
#define HLING_SHOWN     0
#define HLING_NOT_SHOWN 1

typedef struct {
    VkBuffer buffer;
    VkDeviceMemory memory;
    void *mapped;
    VkDeviceSize capacity;
} MappedBuffer;

typedef struct {
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    VkDescriptorSet desc_set;
    VkExtent2D extent;
} OffscreenTarget;

// A buffer that only grows at its end: its first `held` words are the caller's.
typedef struct {
    MappedBuffer buf;
    uint64_t held;
} AppendBuffer;

// Everything one frame in flight owns. `retired` is signalled when its submission is done; until
// then none of it may be written.
typedef struct {
    VkDescriptorSet desc_set;
    VkCommandBuffer cmd;
    VkSemaphore img_avail;
    VkFence retired;
    MappedBuffer instances;
    uint32_t *shadow; // the first `held` words of `instances`
    uint64_t held;
    VkQueryPool stamps; // when the GPU began and ended the frame, if that can be told
    uint64_t traced;    // the recorder's number of the frame being drawn, or 0
    VkBool32 untold;    // `stamps` are of a windowless frame nobody has asked about
} FrameSlot;

typedef struct {
    const uint32_t *words;
    size_t len;
} Spirv;

typedef struct {
    VkInstance instance;
    VkSurfaceKHR surface;
    VkPhysicalDevice phys;
    uint32_t queue_family;
    VkPhysicalDeviceMemoryProperties mem_props;
    uint64_t wl_display;
    uint64_t wl_surface;
    uint32_t width;
    uint32_t height;
    Spirv vert_spv;
    Spirv frag_spv;
    uint32_t losses;
    uint64_t uploaded_bytes;
    FrameTrace *trace;
    TimingSlot *timing; // of the frame being submitted
    // The compositor's last word on the screen's pace, and when it came.
    uint64_t refresh_us, nominal_us, refresh_at_us;
    // How to read the GPU's clock. No bits: it cannot be related to the processor's.
    uint32_t stamp_bits;
    float stamp_ns;
    PFN_vkDestroyInstance pfn_destroy_instance;
    PFN_vkDestroySurfaceKHR pfn_destroy_surface;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR pfn_surf_caps;
    PFN_vkGetPhysicalDeviceSurfaceFormatsKHR pfn_surf_fmts;
    PFN_vkGetPhysicalDeviceSurfacePresentModesKHR pfn_surf_modes;

    // From here on everything belongs to the device and is cleared along with it.
    VkDevice device;
    VkQueue queue;

    VkSwapchainKHR swapchain;
    uint32_t present_mode;
    VkBool32 swap_stale; // still usable, but no longer what the surface wants
    uint32_t swap_format;
    uint32_t swap_color_space;
    VkExtent2D swap_extent;
    VkImage swap_images[MAX_SWAPCHAIN_IMAGES];
    VkImageView swap_views[MAX_SWAPCHAIN_IMAGES];
    // Per image: presentation still waits on it after the frame's slot has been reused.
    VkSemaphore render_done[MAX_SWAPCHAIN_IMAGES];

    VkImage depth_image[MAX_FRAMES_IN_FLIGHT];
    VkDeviceMemory depth_mem[MAX_FRAMES_IN_FLIGHT];
    VkImageView depth_view[MAX_FRAMES_IN_FLIGHT];
    VkBool32 depth_ready[MAX_FRAMES_IN_FLIGHT];

    // What a frame that no window shows is drawn into. One per in-flight slot so back-to-back
    // offscreen frames do not serialize on a shared target.
    OffscreenTarget still[MAX_FRAMES_IN_FLIGHT];
    VkImage still_depth[MAX_FRAMES_IN_FLIGHT];
    VkDeviceMemory still_depth_mem[MAX_FRAMES_IN_FLIGHT];
    VkImageView still_depth_view[MAX_FRAMES_IN_FLIGHT];
    VkBool32 still_ready[MAX_FRAMES_IN_FLIGHT];
    VkExtent2D still_extent;
    uint32_t last_still_slot;

    VkDescriptorSetLayout desc_layout;
    VkDescriptorPool desc_pool;
    VkPipelineLayout pipe_layout;
    VkPipeline pipe_opaque;
    VkPipeline pipe_alpha;
    VkPipeline pipe_alpha_ui;
    VkPipeline pipe_alpha_paint;

    // Multi-pass BackdropBlur + KIND_LAYER post-processing resources
    VkSampler post_sampler;
    VkDescriptorSetLayout post_dsl;
    VkDescriptorPool post_dp;
    VkPipelineLayout post_pl;
    VkPipeline pipe_post_copy;
    VkPipeline pipe_post_blend;
    VkPipeline pipe_post_restore;
    Backdrop *panels;
    OffscreenTarget *crops;
    uint64_t panel_count;
    uint32_t layer_count;
    OffscreenTarget layer_pool[MAX_LAYER_DEPTH];
    uint32_t post_width;
    uint32_t post_height;
    uint32_t post_format;

    VkCommandPool cmd_pool;
    FrameSlot slots[MAX_FRAMES_IN_FLIGHT];
    uint32_t frame_slot;
    AppendBuffer outlines;
    AppendBuffer images;

    // Function tables
    PFN_vkDestroyDevice pfn_destroy_device;
    PFN_vkDeviceWaitIdle pfn_wait_idle;
    PFN_vkCreateSwapchainKHR pfn_create_swapchain;
    PFN_vkDestroySwapchainKHR pfn_destroy_swapchain;
    PFN_vkGetSwapchainImagesKHR pfn_get_swap_images;
    PFN_vkAcquireNextImageKHR pfn_acquire_next;
    PFN_vkQueuePresentKHR pfn_present;
    PFN_vkCreateImage pfn_create_image;
    PFN_vkDestroyImage pfn_destroy_image;
    PFN_vkGetImageMemoryRequirements pfn_img_mem_req;
    PFN_vkBindImageMemory pfn_bind_img_mem;
    PFN_vkCreateImageView pfn_create_view;
    PFN_vkDestroyImageView pfn_destroy_view;
    PFN_vkCreateBuffer pfn_create_buffer;
    PFN_vkDestroyBuffer pfn_destroy_buffer;
    PFN_vkGetBufferMemoryRequirements pfn_buf_mem_req;
    PFN_vkBindBufferMemory pfn_bind_buf_mem;
    PFN_vkAllocateMemory pfn_alloc_mem;
    PFN_vkFreeMemory pfn_free_mem;
    PFN_vkMapMemory pfn_map_mem;
    PFN_vkUnmapMemory pfn_unmap_mem;
    PFN_vkCreateShaderModule pfn_create_shader;
    PFN_vkDestroyShaderModule pfn_destroy_shader;
    PFN_vkCreateDescriptorSetLayout pfn_create_dsl;
    PFN_vkDestroyDescriptorSetLayout pfn_destroy_dsl;
    PFN_vkCreateDescriptorPool pfn_create_dp;
    PFN_vkDestroyDescriptorPool pfn_destroy_dp;
    PFN_vkAllocateDescriptorSets pfn_alloc_ds;
    PFN_vkUpdateDescriptorSets pfn_update_ds;
    PFN_vkCreatePipelineLayout pfn_create_pl;
    PFN_vkDestroyPipelineLayout pfn_destroy_pl;
    PFN_vkCreateGraphicsPipelines pfn_create_pipes;
    PFN_vkDestroyPipeline pfn_destroy_pipe;
    PFN_vkCreateCommandPool pfn_create_cp;
    PFN_vkDestroyCommandPool pfn_destroy_cp;
    PFN_vkAllocateCommandBuffers pfn_alloc_cb;
    PFN_vkBeginCommandBuffer pfn_begin_cb;
    PFN_vkEndCommandBuffer pfn_end_cb;
    PFN_vkCreateSemaphore pfn_create_sem;
    PFN_vkDestroySemaphore pfn_destroy_sem;
    PFN_vkCreateFence pfn_create_fence;
    PFN_vkDestroyFence pfn_destroy_fence;
    PFN_vkWaitForFences pfn_wait_fences;
    PFN_vkResetFences pfn_reset_fences;
    PFN_vkGetFenceStatus pfn_fence_status;
    PFN_vkCreateQueryPool pfn_create_queries;
    PFN_vkDestroyQueryPool pfn_destroy_queries;
    PFN_vkGetQueryPoolResults pfn_query_results;
    PFN_vkCmdResetQueryPool pfn_cmd_reset_queries;
    PFN_vkCmdWriteTimestamp2 pfn_cmd_stamp;
    PFN_vkGetCalibratedTimestamps pfn_calibrate;
    PFN_vkQueueSubmit pfn_queue_submit;
    PFN_vkCmdPipelineBarrier2 pfn_cmd_barrier2;
    PFN_vkCmdBeginRendering pfn_cmd_begin_rendering;
    PFN_vkCmdEndRendering pfn_cmd_end_rendering;
    PFN_vkCmdBindPipeline pfn_cmd_bind_pipe;
    PFN_vkCmdBindDescriptorSets pfn_cmd_bind_ds;
    PFN_vkCmdPushConstants pfn_cmd_push;
    PFN_vkCmdSetViewport pfn_cmd_viewport;
    PFN_vkCmdSetScissor pfn_cmd_scissor;
    PFN_vkCreateSampler pfn_create_sampler;
    PFN_vkDestroySampler pfn_destroy_sampler;
    PFN_vkCmdDraw pfn_cmd_draw;
    PFN_vkCmdCopyImage pfn_cmd_copy_image;
    PFN_vkCmdCopyImageToBuffer pfn_cmd_copy_img_to_buf;
} LinuxGpuState;

// ============================================================================
// Internal Vulkan helpers (all `static` for FFI-3 symbol-prefix discipline)
// ============================================================================

static int32_t find_memory_type(const LinuxGpuState *st, uint32_t type_bits, VkFlags props) {
    for (uint32_t i = 0; i < st->mem_props.memoryTypeCount; i++) {
        if ((type_bits & (1u << i)) && ((st->mem_props.memoryTypes[i].propertyFlags & props) == props)) {
            return (int32_t)i;
        }
    }
    return -1;
}

static void destroy_mapped_buffer(LinuxGpuState *st, MappedBuffer *mb) {
    if (mb->mapped) st->pfn_unmap_mem(st->device, mb->memory);
    if (mb->buffer) st->pfn_destroy_buffer(st->device, mb->buffer, NULL);
    if (mb->memory) st->pfn_free_mem(st->device, mb->memory, NULL);
    memset(mb, 0, sizeof(*mb));
}

// Replaces `mb` with one of at least `need` bytes. No submission may still read the old one.
static VkResult grow_mapped_buffer(LinuxGpuState *st, MappedBuffer *mb, VkDeviceSize need) {
    VkDeviceSize cap = mb->capacity * 2u;
    if (cap < 262144u) cap = 262144u;
    if (cap < need) cap = need;
    destroy_mapped_buffer(st, mb);

    VkBufferCreateInfo bci = {0};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = cap;
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkResult r = st->pfn_create_buffer(st->device, &bci, NULL, &mb->buffer);
    if (r != VK_SUCCESS) return r;

    VkMemoryRequirements req = {0};
    st->pfn_buf_mem_req(st->device, mb->buffer, &req);
    int32_t mt = find_memory_type(st, req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo mai = {0};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = (uint32_t)mt;
    r = mt < 0 ? VK_ERROR_OUT_OF_DEVICE_MEMORY : st->pfn_alloc_mem(st->device, &mai, NULL, &mb->memory);
    if (r == VK_SUCCESS) r = st->pfn_bind_buf_mem(st->device, mb->buffer, mb->memory, 0);
    if (r == VK_SUCCESS) r = st->pfn_map_mem(st->device, mb->memory, 0, cap, 0, &mb->mapped);
    if (r != VK_SUCCESS) {
        destroy_mapped_buffer(st, mb);
        return r;
    }
    mb->capacity = cap;
    return VK_SUCCESS;
}

static void bind_buffer(LinuxGpuState *st, FrameSlot *slot, uint32_t binding, const MappedBuffer *mb) {
    VkDescriptorBufferInfo info = { mb->buffer, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet write = {0};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = slot->desc_set;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = &info;
    st->pfn_update_ds(st->device, 1, &write, 0, NULL);
}

// Brings the slot's own copy of the instance stream up to date, writing only the instances that
// differ from what it holds. The slot's last submission must have retired.
static VkResult write_instances(LinuxGpuState *st, FrameSlot *slot, const uint32_t *words, uint64_t len) {
    VkDeviceSize bytes = (VkDeviceSize)len * sizeof(uint32_t);
    if (bytes > slot->instances.capacity) {
        slot->held = 0;
        VkResult r = grow_mapped_buffer(st, &slot->instances, bytes);
        if (r != VK_SUCCESS) return r;
        uint32_t *shadow = (uint32_t *)realloc(slot->shadow, (size_t)slot->instances.capacity);
        if (!shadow) return VK_ERROR_OUT_OF_HOST_MEMORY;
        slot->shadow = shadow;
        bind_buffer(st, slot, 0, &slot->instances);
    }
    // The mapping may be write-combined, so the comparison reads the shadow.
    st->uploaded_bytes += write_changed_instances(
        (uint32_t *)slot->instances.mapped, slot->shadow, slot->held, words, len);
    if (len > slot->held) slot->held = len;
    return VK_SUCCESS;
}

// Frames in flight keep reading the words they know while new ones are written behind them. Only
// for words that are written over, from `edited[i]` to `edited[i + 1]`, do those frames end first.
static VkResult send_words(
    LinuxGpuState *st, AppendBuffer *ab, uint32_t binding, const uint32_t *words, uint64_t len,
    const uint64_t *edited, uint64_t edited_len
) {
    VkDeviceSize bytes = (VkDeviceSize)len * sizeof(uint32_t);
    VkBool32 anew = len < ab->held || bytes > ab->buf.capacity;
    if (anew || (edited_len > 0u && ab->held > 0u)) {
        VkResult r = st->pfn_wait_idle(st->device);
        if (r != VK_SUCCESS) return r;
        if (anew) ab->held = 0;
        if (bytes > ab->buf.capacity) {
            r = grow_mapped_buffer(st, &ab->buf, bytes);
            if (r != VK_SUCCESS) return r;
            for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
                bind_buffer(st, &st->slots[i], binding, &ab->buf);
            }
        }
    }
    for (uint64_t i = 0; i + 1u < edited_len; i += 2u) {
        uint64_t end = edited[i + 1u] < ab->held ? edited[i + 1u] : ab->held;
        if (edited[i] >= end) continue;
        size_t again = (size_t)(end - edited[i]) * sizeof(uint32_t);
        memcpy((uint32_t *)ab->buf.mapped + edited[i], words + edited[i], again);
        st->uploaded_bytes += again;
    }
    size_t run = (size_t)(len - ab->held) * sizeof(uint32_t);
    if (run > 0) memcpy((uint32_t *)ab->buf.mapped + ab->held, words + ab->held, run);
    st->uploaded_bytes += run;
    ab->held = len;
    return VK_SUCCESS;
}

static void destroy_swapchain_resources(LinuxGpuState *st) {
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
        if (st->depth_view[i]) st->pfn_destroy_view(st->device, st->depth_view[i], NULL);
        if (st->depth_image[i]) st->pfn_destroy_image(st->device, st->depth_image[i], NULL);
        if (st->depth_mem[i]) st->pfn_free_mem(st->device, st->depth_mem[i], NULL);
        st->depth_view[i] = 0;
        st->depth_image[i] = 0;
        st->depth_mem[i] = 0;
        st->depth_ready[i] = VK_FALSE;
    }
    for (uint32_t i = 0; i < MAX_SWAPCHAIN_IMAGES; i++) {
        if (st->swap_views[i]) st->pfn_destroy_view(st->device, st->swap_views[i], NULL);
        if (st->render_done[i]) st->pfn_destroy_sem(st->device, st->render_done[i], NULL);
        st->swap_views[i] = 0;
        st->render_done[i] = 0;
    }
    if (st->swapchain) st->pfn_destroy_swapchain(st->device, st->swapchain, NULL);
    st->swapchain = 0;
}

// D32_SFLOAT depth for the early-Z opaque pass. The caller destroys what a failure left behind.
static VkResult create_depth_target(
    LinuxGpuState *st, VkExtent2D ext, VkImage *image, VkDeviceMemory *memory, VkImageView *target)
{
    VkImageCreateInfo ici = {0};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_D32_SFLOAT;
    ici.extent.width = ext.width;
    ici.extent.height = ext.height;
    ici.extent.depth = 1;
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkResult r = st->pfn_create_image(st->device, &ici, NULL, image);
    if (r != VK_SUCCESS) return r;

    VkMemoryRequirements req = {0};
    st->pfn_img_mem_req(st->device, *image, &req);
    int32_t mt = find_memory_type(st, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt < 0) mt = find_memory_type(st, req.memoryTypeBits, 0);
    if (mt < 0) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, (uint32_t)mt };
    r = st->pfn_alloc_mem(st->device, &mai, NULL, memory);
    if (r == VK_SUCCESS) r = st->pfn_bind_img_mem(st->device, *image, *memory, 0);
    if (r != VK_SUCCESS) return r;

    VkImageViewCreateInfo ivci = {0};
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = *image;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = VK_FORMAT_D32_SFLOAT;
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    ivci.subresourceRange.levelCount = 1;
    ivci.subresourceRange.layerCount = 1;
    return st->pfn_create_view(st->device, &ivci, NULL, target);
}

// The color format the swapchain, the post targets and every pipeline share.
static VkResult pick_format(LinuxGpuState *st) {
    st->swap_format = VK_FORMAT_R8G8B8A8_UNORM;
    st->swap_color_space = 0u;
    if (!st->surface) return VK_SUCCESS;
    VkSurfaceFormatKHR fmts[64];
    uint32_t count = 64u;
    VkResult r = st->pfn_surf_fmts(st->phys, st->surface, &count, fmts);
    if (r < 0) return r;
    if (count == 0u) return VK_ERROR_INITIALIZATION_FAILED;
    uint32_t chosen = 0u;
    for (uint32_t i = 0; i < count; i++) {
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM) {
            chosen = i;
            break;
        }
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_SRGB) chosen = i;
    }
    st->swap_format = fmts[chosen].format;
    st->swap_color_space = fmts[chosen].colorSpace;
    return VK_SUCCESS;
}

static uint32_t clamp_u32(uint32_t v, uint32_t lo, uint32_t hi) {
    if (v < lo) v = lo;
    if (hi > 0u && v > hi) v = hi;
    return v;
}

static uint32_t choose_composite_alpha(VkFlags supported) {
    static const uint32_t order[4] = {
        VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
        VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
        VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
    };
    for (uint32_t i = 0; i < 4u; i++) {
        if (supported & order[i]) return order[i];
    }
    return 0u;
}

// Replaces the swapchain. No submission may still use the old one.
static VkResult create_swapchain_resources(LinuxGpuState *st) {
    destroy_swapchain_resources(st);

    VkSurfaceCapabilitiesKHR caps = {0};
    VkResult r = st->pfn_surf_caps(st->phys, st->surface, &caps);
    if (r != VK_SUCCESS) return r;

    uint32_t present_mode = VK_PRESENT_MODE_FIFO_KHR;
    uint32_t modes[16];
    uint32_t mode_count = 16u;
    if (st->pfn_surf_modes(st->phys, st->surface, &mode_count, modes) >= 0) {
        for (uint32_t i = 0; i < mode_count; i++) {
            if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) present_mode = VK_PRESENT_MODE_MAILBOX_KHR;
        }
    }

    VkExtent2D ext = { st->width, st->height };
    if (caps.currentExtent.width != 0xFFFFFFFFu && caps.currentExtent.height != 0xFFFFFFFFu) {
        ext = caps.currentExtent;
    }
    if (caps.maxImageExtent.width == 0u || caps.maxImageExtent.height == 0u) {
        return VK_ERROR_OUT_OF_DATE_KHR;
    }
    ext.width = clamp_u32(ext.width, caps.minImageExtent.width, caps.maxImageExtent.width);
    ext.height = clamp_u32(ext.height, caps.minImageExtent.height, caps.maxImageExtent.height);
    if (ext.width == 0u || ext.height == 0u) {
        return VK_ERROR_OUT_OF_DATE_KHR;
    }
    uint32_t composite_alpha = choose_composite_alpha(caps.supportedCompositeAlpha);
    if (composite_alpha == 0u) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    st->swap_extent = ext;
    st->present_mode = present_mode;

    uint32_t img_count = caps.minImageCount + 1u;
    if (caps.maxImageCount > 0 && img_count > caps.maxImageCount) img_count = caps.maxImageCount;

    VkSwapchainCreateInfoKHR sci = {0};
    sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sci.surface = st->surface;
    sci.minImageCount = img_count;
    sci.imageFormat = st->swap_format;
    sci.imageColorSpace = st->swap_color_space;
    sci.imageExtent = ext;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) {
        sci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = caps.currentTransform;
    sci.compositeAlpha = composite_alpha;
    sci.presentMode = present_mode;
    sci.clipped = VK_TRUE;
    r = st->pfn_create_swapchain(st->device, &sci, NULL, &st->swapchain);
    if (r != VK_SUCCESS) {
        st->swapchain = 0;
        return r;
    }

    // An acquired index past the arrays would be out of bounds, so VK_INCOMPLETE is a failure.
    uint32_t actual = MAX_SWAPCHAIN_IMAGES;
    r = st->pfn_get_swap_images(st->device, st->swapchain, &actual, st->swap_images);
    if (r > 0) r = VK_ERROR_INITIALIZATION_FAILED;
    VkSemaphoreCreateInfo smci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, NULL, 0 };
    for (uint32_t i = 0; r == VK_SUCCESS && i < actual; i++) {
        VkImageViewCreateInfo ivci = {0};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = st->swap_images[i];
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = st->swap_format;
        ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivci.subresourceRange.levelCount = 1;
        ivci.subresourceRange.layerCount = 1;
        r = st->pfn_create_view(st->device, &ivci, NULL, &st->swap_views[i]);
        if (r == VK_SUCCESS) r = st->pfn_create_sem(st->device, &smci, NULL, &st->render_done[i]);
    }
    for (uint32_t i = 0; r == VK_SUCCESS && i < MAX_FRAMES_IN_FLIGHT; i++) {
        r = create_depth_target(st, ext, &st->depth_image[i], &st->depth_mem[i], &st->depth_view[i]);
    }
    if (r != VK_SUCCESS) {
        destroy_swapchain_resources(st);
        return r;
    }
    st->swap_stale = VK_FALSE;
    return VK_SUCCESS;
}

static VkShaderModule load_shader(LinuxGpuState *st, Spirv spv);

static int create_graphics_pipelines(LinuxGpuState *st, VkShaderModule vert, VkShaderModule frag) {
    VkPipelineShaderStageCreateInfo stages[2];
    memset(stages, 0, sizeof(stages));
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "vs_ui";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "fs_vk";

    VkPipelineVertexInputStateCreateInfo vi = {0};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    VkPipelineInputAssemblyStateCreateInfo ia = {0};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;

    VkPipelineViewportStateCreateInfo vp = {0};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rs = {0};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms = {0};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    uint32_t dyn_states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dyn = {0};
    dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = dyn_states;

    uint32_t color_fmt = st->swap_format;
    VkPipelineRenderingCreateInfo prci = {0};
    prci.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    prci.colorAttachmentCount = 1;
    prci.pColorAttachmentFormats = &color_fmt;
    prci.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;

    // 1. Opaque early-Z pre-pass pipeline.
    VkPipelineDepthStencilStateCreateInfo ds_opaque = {0};
    ds_opaque.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds_opaque.depthTestEnable = VK_TRUE;
    ds_opaque.depthWriteEnable = VK_TRUE;
    ds_opaque.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;

    VkPipelineColorBlendAttachmentState cba_opaque = {0};
    cba_opaque.blendEnable = VK_FALSE;
    cba_opaque.colorWriteMask = 0xFu;
    VkPipelineColorBlendStateCreateInfo cb_opaque = {0};
    cb_opaque.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb_opaque.attachmentCount = 1;
    cb_opaque.pAttachments = &cba_opaque;

    VkGraphicsPipelineCreateInfo gp_opaque = {0};
    gp_opaque.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gp_opaque.pNext = &prci;
    gp_opaque.stageCount = 2;
    gp_opaque.pStages = stages;
    gp_opaque.pVertexInputState = &vi;
    gp_opaque.pInputAssemblyState = &ia;
    gp_opaque.pViewportState = &vp;
    gp_opaque.pRasterizationState = &rs;
    gp_opaque.pMultisampleState = &ms;
    gp_opaque.pDepthStencilState = &ds_opaque;
    gp_opaque.pColorBlendState = &cb_opaque;
    gp_opaque.pDynamicState = &dyn;
    gp_opaque.layout = st->pipe_layout;

    // 2. Premultiplied alpha pass pipeline (reads early-Z depth buffer).
    VkPipelineDepthStencilStateCreateInfo ds_alpha = {0};
    ds_alpha.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds_alpha.depthTestEnable = VK_TRUE;
    ds_alpha.depthWriteEnable = VK_FALSE;
    ds_alpha.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;

    VkPipelineColorBlendAttachmentState cba_alpha = {0};
    cba_alpha.blendEnable = VK_TRUE;
    cba_alpha.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    cba_alpha.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba_alpha.colorBlendOp = VK_BLEND_OP_ADD;
    cba_alpha.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cba_alpha.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba_alpha.alphaBlendOp = VK_BLEND_OP_ADD;
    cba_alpha.colorWriteMask = 0xFu;
    VkPipelineColorBlendStateCreateInfo cb_alpha = {0};
    cb_alpha.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb_alpha.attachmentCount = 1;
    cb_alpha.pAttachments = &cba_alpha;

    VkGraphicsPipelineCreateInfo gp_alpha = gp_opaque;
    gp_alpha.pDepthStencilState = &ds_alpha;
    gp_alpha.pColorBlendState = &cb_alpha;

    VkShaderModule opaque_vs = load_shader(st, (Spirv){k_opaque_vert_spv, sizeof(k_opaque_vert_spv)});
    VkShaderModule opaque_fs = load_shader(st, (Spirv){k_opaque_frag_spv, sizeof(k_opaque_frag_spv)});
    VkShaderModule ui_fs = load_shader(st, (Spirv){k_ui_frag_spv, sizeof(k_ui_frag_spv)});
    VkShaderModule paint_fs = load_shader(st, (Spirv){k_paint_frag_spv, sizeof(k_paint_frag_spv)});
    VkPipelineShaderStageCreateInfo solid[2] = { stages[0], stages[1] };
    solid[0].module = opaque_vs;
    solid[0].pName = "vs_op";
    solid[1].module = opaque_fs;
    solid[1].pName = "fs_op";
    gp_opaque.pStages = solid;

    VkPipelineShaderStageCreateInfo ui[2] = { stages[0], stages[1] };
    ui[1].module = ui_fs;
    ui[1].pName = "fs_ui";
    VkGraphicsPipelineCreateInfo gp_alpha_ui = gp_alpha;
    gp_alpha_ui.pStages = ui;
    VkPipelineShaderStageCreateInfo paint[2] = { stages[0], stages[1] };
    paint[1].module = paint_fs;
    paint[1].pName = "fs_paint";
    VkGraphicsPipelineCreateInfo gp_alpha_paint = gp_alpha;
    gp_alpha_paint.pStages = paint;
    VkGraphicsPipelineCreateInfo infos[4] = { gp_opaque, gp_alpha, gp_alpha_ui, gp_alpha_paint };
    VkPipeline out_pipes[4] = { 0 };
    int ok = opaque_vs && opaque_fs && ui_fs && paint_fs &&
        st->pfn_create_pipes(st->device, 0, 4, infos, NULL, out_pipes) == VK_SUCCESS;
    if (opaque_vs) st->pfn_destroy_shader(st->device, opaque_vs, NULL);
    if (opaque_fs) st->pfn_destroy_shader(st->device, opaque_fs, NULL);
    if (ui_fs) st->pfn_destroy_shader(st->device, ui_fs, NULL);
    if (paint_fs) st->pfn_destroy_shader(st->device, paint_fs, NULL);
    // A failed batch still transfers every non-null pipeline to close_device.
    st->pipe_opaque = out_pipes[0];
    st->pipe_alpha = out_pipes[1];
    st->pipe_alpha_ui = out_pipes[2];
    st->pipe_alpha_paint = out_pipes[3];
    return ok ? 0 : -1;
}

static void destroy_offscreen_target(LinuxGpuState *st, OffscreenTarget *t) {
    if (!st->device) return;
    if (t->view) { st->pfn_destroy_view(st->device, t->view, NULL); t->view = 0; }
    if (t->image) { st->pfn_destroy_image(st->device, t->image, NULL); t->image = 0; }
    if (t->memory) { st->pfn_free_mem(st->device, t->memory, NULL); t->memory = 0; }
    t->desc_set = 0;
}

static void destroy_post_targets(LinuxGpuState *st) {
    for (uint64_t i = 0; i < st->panel_count * 2; ++i) destroy_offscreen_target(st, st->crops + i);
    free_backdrops(st->panels, st->panel_count);
    free(st->crops);
    st->crops = NULL;
    st->panels = NULL;
    st->panel_count = st->layer_count = 0;
    for (uint32_t i = 0; i < MAX_LAYER_DEPTH; i++) {
        destroy_offscreen_target(st, &st->layer_pool[i]);
    }
    if (st->post_dp) {
        st->pfn_destroy_dp(st->device, st->post_dp, NULL);
        st->post_dp = 0;
    }
    st->post_width = 0;
    st->post_height = 0;
    st->post_format = 0;
}

// An image that can be drawn into and copied from. The caller destroys what a failure left behind.
static VkResult create_color_target(LinuxGpuState *st, OffscreenTarget *t, uint32_t w, uint32_t h, uint32_t fmt) {
    t->extent = (VkExtent2D){w, h};
    VkImageCreateInfo ici = {0};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = fmt;
    ici.extent.width = w;
    ici.extent.height = h;
    ici.extent.depth = 1u;
    ici.mipLevels = 1u;
    ici.arrayLayers = 1u;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
              | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkResult r = st->pfn_create_image(st->device, &ici, NULL, &t->image);
    if (r != VK_SUCCESS) return r;

    VkMemoryRequirements req = {0};
    st->pfn_img_mem_req(st->device, t->image, &req);
    int32_t mt = find_memory_type(st, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt < 0) mt = find_memory_type(st, req.memoryTypeBits, 0);
    if (mt < 0) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, (uint32_t)mt };
    r = st->pfn_alloc_mem(st->device, &mai, NULL, &t->memory);
    if (r == VK_SUCCESS) r = st->pfn_bind_img_mem(st->device, t->image, t->memory, 0);
    if (r != VK_SUCCESS) return r;

    VkImageViewCreateInfo ivci = {0};
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = t->image;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = fmt;
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount = 1u;
    ivci.subresourceRange.layerCount = 1u;
    return st->pfn_create_view(st->device, &ivci, NULL, &t->view);
}

static int create_offscreen_target(LinuxGpuState *st, OffscreenTarget *t, uint32_t w, uint32_t h, uint32_t fmt) {
    if (create_color_target(st, t, w, h, fmt) != VK_SUCCESS) return -1;

    VkDescriptorSetAllocateInfo dsai = {0};
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = st->post_dp;
    dsai.descriptorSetCount = 1u;
    dsai.pSetLayouts = &st->post_dsl;
    if (st->pfn_alloc_ds(st->device, &dsai, &t->desc_set) != VK_SUCCESS) return -6;

    VkDescriptorImageInfo img_info = { 0, t->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkDescriptorImageInfo samp_info = { st->post_sampler, 0, VK_IMAGE_LAYOUT_UNDEFINED };
    VkWriteDescriptorSet writes[2];
    memset(writes, 0, sizeof(writes));
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = t->desc_set;
    writes[0].dstBinding = 0u;
    writes[0].descriptorCount = 1u;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writes[0].pImageInfo = &img_info;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = t->desc_set;
    writes[1].dstBinding = 1u;
    writes[1].descriptorCount = 1u;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    writes[1].pImageInfo = &samp_info;
    st->pfn_update_ds(st->device, 2u, writes, 0u, NULL);
    return 0;
}

static int ensure_post_targets(LinuxGpuState *st, uint32_t w, uint32_t h, uint32_t fmt,
    const uint32_t *words, uint32_t count, float scale) {
    if (!st->device || !st->post_dsl || !st->post_sampler) return -1;
    uint64_t n;
    uint32_t layers = post_counts(words, count, &n);
    if (n > (UINT32_MAX - layers) / 2) return -1;
    int same = st->post_width == w && st->post_height == h && st->post_format == fmt
        && st->panel_count == n && st->layer_count == layers;
    for (uint64_t i = 0, j = 0; same && i < count; ++i) {
        const uint32_t *record = words + i * 32;
        if (record[17] != KIND_BACKDROP_BLUR) continue;
        BlurBox a = st->panels[j].box, b = blur_box(record, scale, w, h);
        if (a.sw != b.sw || a.sh != b.sh || a.w != b.w) same = 0;
        st->panels[j++].box = b;
    }
    if (same) return 0;
    st->pfn_wait_idle(st->device);
    destroy_post_targets(st);
    if (n) {
        st->panels = calloc(n, sizeof(*st->panels));
        st->crops = calloc(n * 2, sizeof(*st->crops));
        if (!st->panels || !st->crops) return -1;
    }
    st->panel_count = n;
    st->layer_count = layers;
    uint32_t total_sets = (uint32_t)(n * 2) + layers;
    VkDescriptorPoolSize sizes[2] = {
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, total_sets },
        { VK_DESCRIPTOR_TYPE_SAMPLER, total_sets },
    };
    VkDescriptorPoolCreateInfo dpci = {0};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = total_sets;
    dpci.poolSizeCount = 2u;
    dpci.pPoolSizes = sizes;
    if (st->pfn_create_dp(st->device, &dpci, NULL, &st->post_dp) != VK_SUCCESS) return -2;

    for (uint64_t i = 0, j = 0; i < count; ++i) {
        const uint32_t *record = words + i * 32;
        if (record[17] != KIND_BACKDROP_BLUR) continue;
        BlurBox box = blur_box(record, scale, w, h);
        st->panels[j].box = box;
        OffscreenTarget *pair = st->crops + 2 * j++;
        if (!box.w) continue;
        if (create_offscreen_target(st, pair, box.sw, box.sh, fmt) != 0 ||
            create_offscreen_target(st, pair + 1, box.w, box.sh, fmt) != 0) return -3;
    }
    for (uint32_t i = 0; i < layers; i++) {
        if (create_offscreen_target(st, &st->layer_pool[i], w, h, fmt) != 0) return -5;
    }
    st->post_width = w;
    st->post_height = h;
    st->post_format = fmt;
    return 0;
}

static int create_post_pipelines(LinuxGpuState *st, VkShaderModule vert, VkShaderModule frag) {
    VkSamplerCreateInfo sci = {0};
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter = VK_FILTER_NEAREST;
    sci.minFilter = VK_FILTER_NEAREST;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (st->pfn_create_sampler(st->device, &sci, NULL, &st->post_sampler) != VK_SUCCESS) return -3;

    VkDescriptorSetLayoutBinding bindings[2];
    memset(bindings, 0, sizeof(bindings));
    bindings[0].binding = 0u;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    bindings[0].descriptorCount = 1u;
    bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[1].binding = 1u;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    bindings[1].descriptorCount = 1u;
    bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo dslci = {0};
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = 2u;
    dslci.pBindings = bindings;
    if (st->pfn_create_dsl(st->device, &dslci, NULL, &st->post_dsl) != VK_SUCCESS) return -4;

    VkPushConstantRange pcr = { VK_SHADER_STAGE_FRAGMENT_BIT, 0u, (uint32_t)sizeof(PostParams) };
    VkPipelineLayoutCreateInfo plci = {0};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1u;
    plci.pSetLayouts = &st->post_dsl;
    plci.pushConstantRangeCount = 1u;
    plci.pPushConstantRanges = &pcr;
    if (st->pfn_create_pl(st->device, &plci, NULL, &st->post_pl) != VK_SUCCESS) return -5;

    VkPipelineShaderStageCreateInfo stages[2];
    memset(stages, 0, sizeof(stages));
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "vs_vk";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "fs_vk";

    VkPipelineVertexInputStateCreateInfo vi = {0};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VkPipelineInputAssemblyStateCreateInfo ia = {0};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp = {0};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1u;
    vp.scissorCount = 1u;
    VkPipelineRasterizationStateCreateInfo rs = {0};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = {0};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds_off = {0};
    ds_off.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    uint32_t dyn_states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dyn = {0};
    dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 2u;
    dyn.pDynamicStates = dyn_states;

    uint32_t color_fmt = st->swap_format;
    VkPipelineRenderingCreateInfo prci_copy = {0};
    prci_copy.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    prci_copy.colorAttachmentCount = 1u;
    prci_copy.pColorAttachmentFormats = &color_fmt;

    VkPipelineRenderingCreateInfo prci_blend = prci_copy;
    prci_blend.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;

    VkPipelineColorBlendAttachmentState cba_copy = {0};
    cba_copy.blendEnable = VK_FALSE;
    cba_copy.colorWriteMask = 0xFu;
    VkPipelineColorBlendStateCreateInfo cb_copy = {0};
    cb_copy.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb_copy.attachmentCount = 1u;
    cb_copy.pAttachments = &cba_copy;

    VkPipelineColorBlendAttachmentState cba_blend = {0};
    cba_blend.blendEnable = VK_TRUE;
    cba_blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    cba_blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba_blend.colorBlendOp = VK_BLEND_OP_ADD;
    cba_blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cba_blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba_blend.alphaBlendOp = VK_BLEND_OP_ADD;
    cba_blend.colorWriteMask = 0xFu;
    VkPipelineColorBlendStateCreateInfo cb_blend = {0};
    cb_blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb_blend.attachmentCount = 1u;
    cb_blend.pAttachments = &cba_blend;

    VkGraphicsPipelineCreateInfo gp_copy = {0};
    gp_copy.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gp_copy.pNext = &prci_copy;
    gp_copy.stageCount = 2u;
    gp_copy.pStages = stages;
    gp_copy.pVertexInputState = &vi;
    gp_copy.pInputAssemblyState = &ia;
    gp_copy.pViewportState = &vp;
    gp_copy.pRasterizationState = &rs;
    gp_copy.pMultisampleState = &ms;
    gp_copy.pDepthStencilState = &ds_off;
    gp_copy.pColorBlendState = &cb_copy;
    gp_copy.pDynamicState = &dyn;
    gp_copy.layout = st->post_pl;

    VkGraphicsPipelineCreateInfo gp_blend = gp_copy;
    gp_blend.pNext = &prci_blend;
    gp_blend.pColorBlendState = &cb_blend;

    VkGraphicsPipelineCreateInfo gp_restore = gp_blend;
    gp_restore.pColorBlendState = &cb_copy;
    VkGraphicsPipelineCreateInfo infos[3] = { gp_copy, gp_blend, gp_restore };
    VkPipeline out_pipes[3] = {0};
    VkResult r = st->pfn_create_pipes(st->device, 0, 3u, infos, NULL, out_pipes);
    st->pipe_post_copy = out_pipes[0];
    st->pipe_post_blend = out_pipes[1];
    st->pipe_post_restore = out_pipes[2];
    return r == VK_SUCCESS ? 0 : -6;
}

static void barrier_image(
    LinuxGpuState *st,
    VkCommandBuffer cmd,
    VkImage img,
    uint32_t aspect,
    uint32_t old_layout,
    uint32_t new_layout,
    VkFlags64 src_stage,
    VkFlags64 src_access,
    VkFlags64 dst_stage,
    VkFlags64 dst_access)
{
    VkImageMemoryBarrier2 b = {0};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    b.srcStageMask = src_stage;
    b.srcAccessMask = src_access;
    b.dstStageMask = dst_stage;
    b.dstAccessMask = dst_access;
    b.oldLayout = old_layout;
    b.newLayout = new_layout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = aspect;
    b.subresourceRange.levelCount = 1u;
    b.subresourceRange.layerCount = 1u;
    VkDependencyInfo dep = {0};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.imageMemoryBarrierCount = 1u;
    dep.pImageMemoryBarriers = &b;
    st->pfn_cmd_barrier2(cmd, &dep);
}

static float bits_to_f32(uint32_t bits) {
    float v = 0.0f;
    memcpy(&v, &bits, sizeof(v));
    return v;
}

#define FAST_ALPHA_KIND_MASK ((1u << 0u) | (1u << 2u) | (1u << 5u) | (1u << 15u))

static VkPipeline alpha_for(LinuxGpuState *st, VkPipeline alpha, uint32_t kind) {
    if (kind == KIND_CARD_FIELD) return st->pipe_alpha;
    if (alpha != st->pipe_alpha_ui || (kind < 16u && ((1u << kind) & FAST_ALPHA_KIND_MASK))) return alpha;
    if (st->vert_spv.words != k_uber_vert_spv || st->frag_spv.words != k_uber_frag_spv) return st->pipe_alpha;
    return st->pipe_alpha_paint;
}

// `flags` holds the flags of every record of the batch.
static void flush_uber_batch(
    LinuxGpuState *st,
    VkCommandBuffer cmd,
    VkDescriptorSet desc_set,
    uint32_t batch_start,
    uint32_t batch_count,
    uint32_t flags,
    VkPipeline alpha,
    float viewport_w,
    float viewport_h,
    float scale_factor)
{
    if (batch_count == 0u) return;
    st->pfn_cmd_bind_ds(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, st->pipe_layout, 0u, 1u, &desc_set, 0u, NULL);
    PushGlobals pc = { 0, 0, 0, viewport_w, viewport_h, scale_factor, batch_start + batch_start + batch_count - 1u };
    if (flags & FLAG_OPAQUE) {
        st->pfn_cmd_bind_pipe(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, st->pipe_opaque);
        st->pfn_cmd_push(cmd, st->pipe_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0u, (uint32_t)sizeof(pc), &pc);
        st->pfn_cmd_draw(cmd, 4u, batch_count, 0u, batch_start);
    }

    st->pfn_cmd_bind_pipe(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, alpha);
    st->pfn_cmd_push(cmd, st->pipe_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0u, (uint32_t)sizeof(pc), &pc);
    st->pfn_cmd_draw(cmd, 4u, batch_count, 0u, batch_start);
}

static void draw_post(LinuxGpuState *st, VkCommandBuffer cmd, VkPipeline pipe,
                      OffscreenTarget *texture, PostParams *params) {
    params->src_w = texture->extent.width;
    params->src_h = texture->extent.height;
    st->pfn_cmd_bind_pipe(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    st->pfn_cmd_bind_ds(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, st->post_pl, 0, 1, &texture->desc_set, 0, NULL);
    st->pfn_cmd_push(cmd, st->post_pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(*params), params);
    st->pfn_cmd_draw(cmd, 3, 1, 0, 0);
}

static void sample_target(LinuxGpuState *st, VkCommandBuffer cmd, OffscreenTarget *texture) {
    barrier_image(st, cmd, texture->image, VK_IMAGE_ASPECT_COLOR_BIT,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

// Unified multi-pass Vulkan 1.3 recorder used by both live swapchain and offscreen readback.
// Leaves `root_img` in VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL on return.
static void record_scene_passes(
    LinuxGpuState *st,
    VkCommandBuffer cmd,
    VkDescriptorSet desc_set,
    VkImage root_img,
    VkImageView root_view,
    VkBool32 root_ready,
    VkImage depth_img,
    VkImageView depth_view,
    VkBool32 depth_ready,
    VkExtent2D extent,
    uint32_t color_fmt,
    const uint32_t *instances_ptr,
    uint32_t inst_count,
    float viewport_w,
    float viewport_h,
    float scale_factor,
    uint32_t bg_rgba)
{
    int has_special = 0;
    VkPipeline alpha = st->pipe_alpha_ui;
    uint32_t flags = 0u;
    for (uint32_t i = 0; i < inst_count; i++) {
        const uint32_t *w = instances_ptr + (uint64_t)i * 32u;
        uint32_t kind = w[17];
        if (kind == KIND_BACKDROP_BLUR || kind == KIND_LAYER || kind == KIND_LAYER_END) {
            has_special = 1;
            alpha = st->pipe_alpha;
            break;
        }
        alpha = alpha_for(st, alpha, kind);
        flags |= w[30];
    }
    int can_multipass = has_special && (ensure_post_targets(st, extent.width, extent.height, color_fmt, instances_ptr, inst_count, scale_factor) == 0);

    if (!root_ready) {
        barrier_image(st, cmd, root_img, VK_IMAGE_ASPECT_COLOR_BIT,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            // Wait for swapchain acquire semaphore (no-op for freshly created offscreen targets).
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    }
    if (!depth_ready) {
        barrier_image(st, cmd, depth_img, VK_IMAGE_ASPECT_DEPTH_BIT,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
            VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    }

    VkViewport vp = { 0.0f, 0.0f, (float)extent.width, (float)extent.height, 0.0f, 1.0f };
    VkRect2D sc = { { 0, 0 }, extent };

    VkRenderingAttachmentInfo color_att = {0};
    color_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color_att.imageView = root_view;
    color_att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color_att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color_att.clearValue.float32[0] = (float)((bg_rgba >> 24) & 0xFFu) / 255.0f;
    color_att.clearValue.float32[1] = (float)((bg_rgba >> 16) & 0xFFu) / 255.0f;
    color_att.clearValue.float32[2] = (float)((bg_rgba >> 8) & 0xFFu) / 255.0f;
    color_att.clearValue.float32[3] = (float)(bg_rgba & 0xFFu) / 255.0f;

    VkRenderingAttachmentInfo depth_att = {0};
    depth_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depth_att.imageView = depth_view;
    depth_att.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    depth_att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth_att.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depth_att.clearValue.depthStencil.depth = 1.0f;

    VkRenderingInfo rinfo = {0};
    rinfo.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    rinfo.renderArea.extent = extent;
    rinfo.layerCount = 1u;
    rinfo.colorAttachmentCount = 1u;
    rinfo.pColorAttachments = &color_att;
    rinfo.pDepthAttachment = &depth_att;
    st->pfn_cmd_begin_rendering(cmd, &rinfo);
    st->pfn_cmd_viewport(cmd, 0u, 1u, &vp);
    st->pfn_cmd_scissor(cmd, 0u, 1u, &sc);

    if (!can_multipass) {
        // The scan stopped at the first special, and what follows it can be opaque.
        if (has_special) flags |= FLAG_OPAQUE;
        flush_uber_batch(st, cmd, desc_set, 0u, inst_count, flags, alpha, viewport_w, viewport_h, scale_factor);
        st->pfn_cmd_end_rendering(cmd);
        return;
    }

    // Active render-target stack for nested KIND_LAYER / KIND_LAYER_END.
    VkImage stack_img[MAX_LAYER_DEPTH + 1u];
    VkImageView stack_view[MAX_LAYER_DEPTH + 1u];
    float stack_opacity[MAX_LAYER_DEPTH + 1u];
    uint32_t stack_top = 0u;
    uint32_t starts[MAX_LAYER_DEPTH + 1u] = {0};
    uint64_t panel_index = 0;
    BlurResources resources = { st->outlines.buf.mapped, st->images.buf.mapped,
        st->outlines.held, st->images.held, 0 };
    stack_img[0] = root_img;
    stack_view[0] = root_view;
    stack_opacity[0] = 1.0f;

    uint32_t batch_start = 0u;
    flags = 0u;
    alpha = st->pipe_alpha_ui;
    for (uint32_t i = 0; i < inst_count; i++) {
        const uint32_t *w = instances_ptr + (uint64_t)i * 32u;
        uint32_t kind = w[17];
        if (kind != KIND_BACKDROP_BLUR && kind != KIND_LAYER && kind != KIND_LAYER_END) {
            alpha = alpha_for(st, alpha, kind);
            flags |= w[30];
            continue;
        }
        flush_uber_batch(st, cmd, desc_set, batch_start, i - batch_start, flags, alpha, viewport_w, viewport_h, scale_factor);
        batch_start = i + 1u;
        flags = 0u;
        alpha = st->pipe_alpha_ui;

        if (kind == KIND_BACKDROP_BLUR) {
            uint64_t index = panel_index++;
            Backdrop *panel = &st->panels[index];
            BlurBox box = panel->box;
            if (!box.w) continue;
            backdrop_update(st->panels, index, instances_ptr, starts[stack_top], i,
                extent.width, extent.height, scale_factor, viewport_w, viewport_h, bg_rgba, resources);
            if (st->vert_spv.words != k_uber_vert_spv || st->frag_spv.words != k_uber_frag_spv)
                panel->hit = 0;
            OffscreenTarget *source = st->crops + index * 2, *horizontal = source + 1;
            PostParams pp = {.origin_x = box.sx, .origin_y = box.sy, .scale = scale_factor,
                .inset = box.x - box.sx, .clip_flags = w[30] & ~15u, .radius = box.radius};
            memcpy(pp.rect, w, 16);
            memcpy(pp.radii, w + 4, 16);
            memcpy(pp.clip, w + 24, 16);
            if (!panel->hit) {
                VkImage cur_img = stack_img[stack_top];
                st->pfn_cmd_end_rendering(cmd);
                barrier_image(st, cmd, cur_img, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
                barrier_image(st, cmd, source->image, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                    VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);

                VkImageCopy icopy = {0};
                icopy.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                icopy.srcSubresource.layerCount = 1u;
                icopy.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                icopy.dstSubresource.layerCount = 1u;
                icopy.srcOffset = (VkOffset3D){box.sx, box.sy, 0};
                icopy.extent.width = box.sw;
                icopy.extent.height = box.sh;
                icopy.extent.depth = 1u;
                st->pfn_cmd_copy_image(cmd, cur_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    source->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &icopy);

                barrier_image(st, cmd, source->image, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
                barrier_image(st, cmd, horizontal->image, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

                VkRenderingAttachmentInfo att = color_att;
                att.imageView = horizontal->view;
                att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                VkRenderingInfo pass = rinfo;
                pass.pColorAttachments = &att;
                pass.pDepthAttachment = NULL;
                pass.renderArea.extent = (VkExtent2D){box.w, box.sh};
                VkViewport crop = {0, 0, box.w, box.sh, 0, 1};
                st->pfn_cmd_begin_rendering(cmd, &pass);
                st->pfn_cmd_viewport(cmd, 0, 1, &crop);
                st->pfn_cmd_scissor(cmd, 0, 1, &pass.renderArea);
                draw_post(st, cmd, st->pipe_post_copy, source, &pp);
                st->pfn_cmd_end_rendering(cmd);

                sample_target(st, cmd, horizontal);
                barrier_image(st, cmd, source->image, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                    VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
                att.imageView = source->view;
                att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                pass.pDepthAttachment = &depth_att;
                pass.renderArea.extent.width = box.sw;
                crop.width = box.sw;
                VkRect2D mask = {{box.x - box.sx, box.y - box.sy}, {box.w, box.h}};
                st->pfn_cmd_begin_rendering(cmd, &pass);
                st->pfn_cmd_viewport(cmd, 0, 1, &crop);
                st->pfn_cmd_scissor(cmd, 0, 1, &mask);
                pp.mode = 1;
                draw_post(st, cmd, st->pipe_post_blend, horizontal, &pp);
                st->pfn_cmd_end_rendering(cmd);
                sample_target(st, cmd, source);

                barrier_image(st, cmd, cur_img, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                    VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
                color_att.imageView = stack_view[stack_top];
                color_att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                st->pfn_cmd_begin_rendering(cmd, &rinfo);
                st->pfn_cmd_viewport(cmd, 0, 1, &vp);
            }
            VkRect2D region = {{box.x, box.y}, {box.w, box.h}};
            st->pfn_cmd_scissor(cmd, 0, 1, &region);
            pp.mode = 3;
            draw_post(st, cmd, st->pipe_post_restore, source, &pp);
            st->pfn_cmd_scissor(cmd, 0, 1, &sc);
        } else if (kind == KIND_LAYER && stack_top < MAX_LAYER_DEPTH) {
            st->pfn_cmd_end_rendering(cmd);
            OffscreenTarget *lt = &st->layer_pool[stack_top];
            stack_top += 1u;
            starts[stack_top] = i + 1;
            stack_img[stack_top] = lt->image;
            stack_view[stack_top] = lt->view;
            stack_opacity[stack_top] = bits_to_f32(w[18]);

            barrier_image(st, cmd, lt->image, VK_IMAGE_ASPECT_COLOR_BIT,
                VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

            color_att.imageView = lt->view;
            color_att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            color_att.clearValue.float32[0] = 0.0f;
            color_att.clearValue.float32[1] = 0.0f;
            color_att.clearValue.float32[2] = 0.0f;
            color_att.clearValue.float32[3] = 0.0f;
            depth_att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            st->pfn_cmd_begin_rendering(cmd, &rinfo);
            st->pfn_cmd_viewport(cmd, 0u, 1u, &vp);
            st->pfn_cmd_scissor(cmd, 0u, 1u, &sc);
        } else if (kind == KIND_LAYER_END && stack_top > 0u) {
            st->pfn_cmd_end_rendering(cmd);
            float layer_op = stack_opacity[stack_top];
            stack_top -= 1u;
            OffscreenTarget *lt = &st->layer_pool[stack_top];

            barrier_image(st, cmd, lt->image, VK_IMAGE_ASPECT_COLOR_BIT,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

            color_att.imageView = stack_view[stack_top];
            color_att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            depth_att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            st->pfn_cmd_begin_rendering(cmd, &rinfo);
            st->pfn_cmd_viewport(cmd, 0u, 1u, &vp);
            st->pfn_cmd_scissor(cmd, 0u, 1u, &sc);

            PostParams pp = {.opacity = layer_op, .mode = 2u};
            draw_post(st, cmd, st->pipe_post_blend, lt, &pp);
        }
    }

    flush_uber_batch(st, cmd, desc_set, batch_start, inst_count - batch_start, flags, alpha, viewport_w, viewport_h, scale_factor);
    st->pfn_cmd_end_rendering(cmd);
}

static void load_device_procs(LinuxGpuState *st) {
    VkDevice d = st->device;
    st->pfn_destroy_device      = (PFN_vkDestroyDevice)vkGetDeviceProcAddr(d, "vkDestroyDevice");
    st->pfn_wait_idle           = (PFN_vkDeviceWaitIdle)vkGetDeviceProcAddr(d, "vkDeviceWaitIdle");
    st->pfn_create_swapchain    = (PFN_vkCreateSwapchainKHR)vkGetDeviceProcAddr(d, "vkCreateSwapchainKHR");
    st->pfn_destroy_swapchain   = (PFN_vkDestroySwapchainKHR)vkGetDeviceProcAddr(d, "vkDestroySwapchainKHR");
    st->pfn_get_swap_images     = (PFN_vkGetSwapchainImagesKHR)vkGetDeviceProcAddr(d, "vkGetSwapchainImagesKHR");
    st->pfn_acquire_next        = (PFN_vkAcquireNextImageKHR)vkGetDeviceProcAddr(d, "vkAcquireNextImageKHR");
    st->pfn_present             = (PFN_vkQueuePresentKHR)vkGetDeviceProcAddr(d, "vkQueuePresentKHR");
    st->pfn_create_image        = (PFN_vkCreateImage)vkGetDeviceProcAddr(d, "vkCreateImage");
    st->pfn_destroy_image       = (PFN_vkDestroyImage)vkGetDeviceProcAddr(d, "vkDestroyImage");
    st->pfn_img_mem_req         = (PFN_vkGetImageMemoryRequirements)vkGetDeviceProcAddr(d, "vkGetImageMemoryRequirements");
    st->pfn_bind_img_mem        = (PFN_vkBindImageMemory)vkGetDeviceProcAddr(d, "vkBindImageMemory");
    st->pfn_create_view         = (PFN_vkCreateImageView)vkGetDeviceProcAddr(d, "vkCreateImageView");
    st->pfn_destroy_view        = (PFN_vkDestroyImageView)vkGetDeviceProcAddr(d, "vkDestroyImageView");
    st->pfn_create_buffer       = (PFN_vkCreateBuffer)vkGetDeviceProcAddr(d, "vkCreateBuffer");
    st->pfn_destroy_buffer      = (PFN_vkDestroyBuffer)vkGetDeviceProcAddr(d, "vkDestroyBuffer");
    st->pfn_buf_mem_req         = (PFN_vkGetBufferMemoryRequirements)vkGetDeviceProcAddr(d, "vkGetBufferMemoryRequirements");
    st->pfn_bind_buf_mem        = (PFN_vkBindBufferMemory)vkGetDeviceProcAddr(d, "vkBindBufferMemory");
    st->pfn_alloc_mem           = (PFN_vkAllocateMemory)vkGetDeviceProcAddr(d, "vkAllocateMemory");
    st->pfn_free_mem            = (PFN_vkFreeMemory)vkGetDeviceProcAddr(d, "vkFreeMemory");
    st->pfn_map_mem             = (PFN_vkMapMemory)vkGetDeviceProcAddr(d, "vkMapMemory");
    st->pfn_unmap_mem           = (PFN_vkUnmapMemory)vkGetDeviceProcAddr(d, "vkUnmapMemory");
    st->pfn_create_shader       = (PFN_vkCreateShaderModule)vkGetDeviceProcAddr(d, "vkCreateShaderModule");
    st->pfn_destroy_shader      = (PFN_vkDestroyShaderModule)vkGetDeviceProcAddr(d, "vkDestroyShaderModule");
    st->pfn_create_dsl          = (PFN_vkCreateDescriptorSetLayout)vkGetDeviceProcAddr(d, "vkCreateDescriptorSetLayout");
    st->pfn_destroy_dsl         = (PFN_vkDestroyDescriptorSetLayout)vkGetDeviceProcAddr(d, "vkDestroyDescriptorSetLayout");
    st->pfn_create_dp           = (PFN_vkCreateDescriptorPool)vkGetDeviceProcAddr(d, "vkCreateDescriptorPool");
    st->pfn_destroy_dp          = (PFN_vkDestroyDescriptorPool)vkGetDeviceProcAddr(d, "vkDestroyDescriptorPool");
    st->pfn_alloc_ds            = (PFN_vkAllocateDescriptorSets)vkGetDeviceProcAddr(d, "vkAllocateDescriptorSets");
    st->pfn_update_ds           = (PFN_vkUpdateDescriptorSets)vkGetDeviceProcAddr(d, "vkUpdateDescriptorSets");
    st->pfn_create_pl           = (PFN_vkCreatePipelineLayout)vkGetDeviceProcAddr(d, "vkCreatePipelineLayout");
    st->pfn_destroy_pl          = (PFN_vkDestroyPipelineLayout)vkGetDeviceProcAddr(d, "vkDestroyPipelineLayout");
    st->pfn_create_pipes        = (PFN_vkCreateGraphicsPipelines)vkGetDeviceProcAddr(d, "vkCreateGraphicsPipelines");
    st->pfn_destroy_pipe        = (PFN_vkDestroyPipeline)vkGetDeviceProcAddr(d, "vkDestroyPipeline");
    st->pfn_create_cp           = (PFN_vkCreateCommandPool)vkGetDeviceProcAddr(d, "vkCreateCommandPool");
    st->pfn_destroy_cp          = (PFN_vkDestroyCommandPool)vkGetDeviceProcAddr(d, "vkDestroyCommandPool");
    st->pfn_alloc_cb            = (PFN_vkAllocateCommandBuffers)vkGetDeviceProcAddr(d, "vkAllocateCommandBuffers");
    st->pfn_begin_cb            = (PFN_vkBeginCommandBuffer)vkGetDeviceProcAddr(d, "vkBeginCommandBuffer");
    st->pfn_end_cb              = (PFN_vkEndCommandBuffer)vkGetDeviceProcAddr(d, "vkEndCommandBuffer");
    st->pfn_create_sem          = (PFN_vkCreateSemaphore)vkGetDeviceProcAddr(d, "vkCreateSemaphore");
    st->pfn_destroy_sem         = (PFN_vkDestroySemaphore)vkGetDeviceProcAddr(d, "vkDestroySemaphore");
    st->pfn_create_fence        = (PFN_vkCreateFence)vkGetDeviceProcAddr(d, "vkCreateFence");
    st->pfn_destroy_fence       = (PFN_vkDestroyFence)vkGetDeviceProcAddr(d, "vkDestroyFence");
    st->pfn_wait_fences         = (PFN_vkWaitForFences)vkGetDeviceProcAddr(d, "vkWaitForFences");
    st->pfn_reset_fences        = (PFN_vkResetFences)vkGetDeviceProcAddr(d, "vkResetFences");
    st->pfn_fence_status        = (PFN_vkGetFenceStatus)vkGetDeviceProcAddr(d, "vkGetFenceStatus");
    st->pfn_create_queries      = (PFN_vkCreateQueryPool)vkGetDeviceProcAddr(d, "vkCreateQueryPool");
    st->pfn_destroy_queries     = (PFN_vkDestroyQueryPool)vkGetDeviceProcAddr(d, "vkDestroyQueryPool");
    st->pfn_query_results       = (PFN_vkGetQueryPoolResults)vkGetDeviceProcAddr(d, "vkGetQueryPoolResults");
    st->pfn_cmd_reset_queries   = (PFN_vkCmdResetQueryPool)vkGetDeviceProcAddr(d, "vkCmdResetQueryPool");
    st->pfn_cmd_stamp           = (PFN_vkCmdWriteTimestamp2)vkGetDeviceProcAddr(d, "vkCmdWriteTimestamp2");
    st->pfn_queue_submit        = (PFN_vkQueueSubmit)vkGetDeviceProcAddr(d, "vkQueueSubmit");
    st->pfn_cmd_barrier2        = (PFN_vkCmdPipelineBarrier2)vkGetDeviceProcAddr(d, "vkCmdPipelineBarrier2");
    st->pfn_cmd_begin_rendering = (PFN_vkCmdBeginRendering)vkGetDeviceProcAddr(d, "vkCmdBeginRendering");
    st->pfn_cmd_end_rendering   = (PFN_vkCmdEndRendering)vkGetDeviceProcAddr(d, "vkCmdEndRendering");
    st->pfn_cmd_bind_pipe       = (PFN_vkCmdBindPipeline)vkGetDeviceProcAddr(d, "vkCmdBindPipeline");
    st->pfn_cmd_bind_ds         = (PFN_vkCmdBindDescriptorSets)vkGetDeviceProcAddr(d, "vkCmdBindDescriptorSets");
    st->pfn_cmd_push            = (PFN_vkCmdPushConstants)vkGetDeviceProcAddr(d, "vkCmdPushConstants");
    st->pfn_cmd_viewport        = (PFN_vkCmdSetViewport)vkGetDeviceProcAddr(d, "vkCmdSetViewport");
    st->pfn_cmd_scissor         = (PFN_vkCmdSetScissor)vkGetDeviceProcAddr(d, "vkCmdSetScissor");
    st->pfn_create_sampler      = (PFN_vkCreateSampler)vkGetDeviceProcAddr(d, "vkCreateSampler");
    st->pfn_destroy_sampler     = (PFN_vkDestroySampler)vkGetDeviceProcAddr(d, "vkDestroySampler");
    st->pfn_cmd_draw            = (PFN_vkCmdDraw)vkGetDeviceProcAddr(d, "vkCmdDraw");
    st->pfn_cmd_copy_image      = (PFN_vkCmdCopyImage)vkGetDeviceProcAddr(d, "vkCmdCopyImage");
    st->pfn_cmd_copy_img_to_buf = (PFN_vkCmdCopyImageToBuffer)vkGetDeviceProcAddr(d, "vkCmdCopyImageToBuffer");
}

static VkResult open_surface(LinuxGpuState *st) {
    PFN_vkCreateWaylandSurfaceKHR pfn_surf =
        (PFN_vkCreateWaylandSurfaceKHR)vkGetInstanceProcAddr(st->instance, "vkCreateWaylandSurfaceKHR");
    if (!pfn_surf) return VK_ERROR_SURFACE_LOST_KHR;
    VkWaylandSurfaceCreateInfoKHR sci = {0};
    sci.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
    sci.display = (void *)(uintptr_t)st->wl_display;
    sci.surface = (void *)(uintptr_t)st->wl_surface;
    return pfn_surf(st->instance, &sci, NULL, &st->surface);
}

// The first device with a queue that draws and, for a window, presents to its surface.
static VkBool32 pick_device(LinuxGpuState *st) {
    PFN_vkEnumeratePhysicalDevices pfn_enum =
        (PFN_vkEnumeratePhysicalDevices)vkGetInstanceProcAddr(st->instance, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceQueueFamilyProperties pfn_qfp =
        (PFN_vkGetPhysicalDeviceQueueFamilyProperties)vkGetInstanceProcAddr(st->instance, "vkGetPhysicalDeviceQueueFamilyProperties");
    PFN_vkGetPhysicalDeviceSurfaceSupportKHR pfn_ssup =
        (PFN_vkGetPhysicalDeviceSurfaceSupportKHR)vkGetInstanceProcAddr(st->instance, "vkGetPhysicalDeviceSurfaceSupportKHR");
    PFN_vkGetPhysicalDeviceMemoryProperties pfn_mp =
        (PFN_vkGetPhysicalDeviceMemoryProperties)vkGetInstanceProcAddr(st->instance, "vkGetPhysicalDeviceMemoryProperties");

    PFN_vkGetPhysicalDeviceProperties pfn_props =
        (PFN_vkGetPhysicalDeviceProperties)vkGetInstanceProcAddr(st->instance, "vkGetPhysicalDeviceProperties");

    VkPhysicalDevice devs[16];
    uint32_t dev_count = 16u;
    if (pfn_enum(st->instance, &dev_count, devs) < 0) return VK_FALSE;
    for (uint32_t d = 0; d < dev_count; d++) {
        VkQueueFamilyProperties qps[16];
        uint32_t qcount = 16u;
        pfn_qfp(devs[d], &qcount, qps);
        for (uint32_t q = 0; q < qcount; q++) {
            VkBool32 fits = (qps[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
            if (fits && st->surface && pfn_ssup(devs[d], q, st->surface, &fits) != VK_SUCCESS) fits = VK_FALSE;
            if (!fits) continue;
            st->phys = devs[d];
            st->queue_family = q;
            st->stamp_bits = qps[q].timestampValidBits;
            VkPhysicalDeviceProperties props;
            pfn_props(st->phys, &props);
            st->stamp_ns = props.timestampPeriod;
            pfn_mp(st->phys, &st->mem_props);
            return VK_TRUE;
        }
    }
    return VK_FALSE;
}

// The extension that relates the GPU's clock to the one input and presentation times are in, or
// NULL when the device has none.
static const char *clock_extension(LinuxGpuState *st) {
    static const char *names[2] = { "VK_KHR_calibrated_timestamps", "VK_EXT_calibrated_timestamps" };
    static const char *domains[2] = {
        "vkGetPhysicalDeviceCalibrateableTimeDomainsKHR", "vkGetPhysicalDeviceCalibrateableTimeDomainsEXT"
    };
    PFN_vkEnumerateDeviceExtensionProperties pfn_exts = (PFN_vkEnumerateDeviceExtensionProperties)
        vkGetInstanceProcAddr(st->instance, "vkEnumerateDeviceExtensionProperties");
    uint32_t count = 0;
    if (!st->stamp_bits || pfn_exts(st->phys, NULL, &count, NULL) != VK_SUCCESS) return NULL;
    VkExtensionProperties *exts = (VkExtensionProperties *)calloc(count + 1u, sizeof(*exts));
    if (!exts) return NULL;
    if (pfn_exts(st->phys, NULL, &count, exts) < 0) count = 0;
    const char *found = NULL;
    for (uint32_t n = 0; n < 2u && !found; n++) {
        for (uint32_t i = 0; i < count; i++) {
            if (strcmp(exts[i].extensionName, names[n]) != 0) continue;
            PFN_vkGetPhysicalDeviceCalibrateableTimeDomains pfn_domains =
                (PFN_vkGetPhysicalDeviceCalibrateableTimeDomains)vkGetInstanceProcAddr(st->instance, domains[n]);
            uint32_t have[8], have_count = 8u, wanted = 0;
            if (!pfn_domains || pfn_domains(st->phys, &have_count, have) < 0) break;
            for (uint32_t d = 0; d < have_count; d++) {
                if (have[d] == VK_TIME_DOMAIN_DEVICE) wanted |= 1u;
                if (have[d] == VK_TIME_DOMAIN_CLOCK_MONOTONIC) wanted |= 2u;
            }
            if (wanted == 3u) found = names[n];
            break;
        }
    }
    free(exts);
    return found;
}

static VkResult create_frame_layout(LinuxGpuState *st) {
    // Binding 0 = Instance SSBO, binding 1 = OutlineStore SSBO, binding 2 = ImageStore SSBO.
    VkDescriptorSetLayoutBinding bindings[3];
    memset(bindings, 0, sizeof(bindings));
    for (uint32_t i = 0; i < 3u; i++) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    bindings[0].stageFlags |= VK_SHADER_STAGE_VERTEX_BIT;

    VkDescriptorSetLayoutCreateInfo dslci = {0};
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = 3;
    dslci.pBindings = bindings;
    VkResult r = st->pfn_create_dsl(st->device, &dslci, NULL, &st->desc_layout);
    if (r != VK_SUCCESS) return r;

    VkDescriptorPoolSize pool_sz = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3u * MAX_FRAMES_IN_FLIGHT };
    VkDescriptorPoolCreateInfo dpci = {0};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = MAX_FRAMES_IN_FLIGHT;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &pool_sz;
    r = st->pfn_create_dp(st->device, &dpci, NULL, &st->desc_pool);
    if (r != VK_SUCCESS) return r;

    VkPushConstantRange pcr = {
        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
        0,
        (uint32_t)sizeof(PushGlobals),
    };
    VkPipelineLayoutCreateInfo plci = {0};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &st->desc_layout;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    r = st->pfn_create_pl(st->device, &plci, NULL, &st->pipe_layout);
    if (r != VK_SUCCESS) return r;

    VkCommandPoolCreateInfo cpci = {0};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = st->queue_family;
    return st->pfn_create_cp(st->device, &cpci, NULL, &st->cmd_pool);
}

static VkResult open_slot(LinuxGpuState *st, FrameSlot *slot) {
    VkDescriptorSetAllocateInfo dsai = {0};
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = st->desc_pool;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &st->desc_layout;
    VkCommandBufferAllocateInfo cbai = {0};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = st->cmd_pool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VkSemaphoreCreateInfo smci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, NULL, 0 };
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, VK_FENCE_CREATE_SIGNALED_BIT };

    VkResult r = st->pfn_alloc_ds(st->device, &dsai, &slot->desc_set);
    if (r == VK_SUCCESS) r = st->pfn_alloc_cb(st->device, &cbai, &slot->cmd);
    if (r == VK_SUCCESS) r = st->pfn_create_sem(st->device, &smci, NULL, &slot->img_avail);
    if (r == VK_SUCCESS) r = st->pfn_create_fence(st->device, &fci, NULL, &slot->retired);
    if (r == VK_SUCCESS) r = grow_mapped_buffer(st, &slot->instances, 0);
    if (r == VK_SUCCESS && (st->surface ? st->pfn_calibrate != NULL : st->stamp_bits != 0u)) {
        VkQueryPoolCreateInfo qpci = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, 2, 0 };
        r = st->pfn_create_queries(st->device, &qpci, NULL, &slot->stamps);
    }
    if (r != VK_SUCCESS) return r;
    slot->shadow = (uint32_t *)malloc((size_t)slot->instances.capacity);
    if (!slot->shadow) return VK_ERROR_OUT_OF_HOST_MEMORY;
    bind_buffer(st, slot, 0, &slot->instances);
    bind_buffer(st, slot, 1, &st->outlines.buf);
    bind_buffer(st, slot, 2, &st->images.buf);
    return VK_SUCCESS;
}

static void destroy_still(LinuxGpuState *st) {
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
        destroy_offscreen_target(st, &st->still[i]);
        if (st->still_depth_view[i]) st->pfn_destroy_view(st->device, st->still_depth_view[i], NULL);
        if (st->still_depth[i]) st->pfn_destroy_image(st->device, st->still_depth[i], NULL);
        if (st->still_depth_mem[i]) st->pfn_free_mem(st->device, st->still_depth_mem[i], NULL);
        st->still_depth_view[i] = 0;
        st->still_depth[i] = 0;
        st->still_depth_mem[i] = 0;
        st->still_ready[i] = VK_FALSE;
    }
    st->last_still_slot = 0;
}

static VkResult ensure_still(LinuxGpuState *st) {
    VkExtent2D ext = { st->width, st->height };
    if (st->still_depth_view[0] && st->still_extent.width == ext.width && st->still_extent.height == ext.height) {
        return VK_SUCCESS;
    }
    VkResult r = st->pfn_wait_idle(st->device);
    if (r != VK_SUCCESS) return r;
    destroy_still(st);
    st->still_extent = ext;
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
        r = create_color_target(st, &st->still[i], ext.width, ext.height, st->swap_format);
        if (r == VK_SUCCESS) {
            r = create_depth_target(st, ext, &st->still_depth[i], &st->still_depth_mem[i], &st->still_depth_view[i]);
        }
        if (r != VK_SUCCESS) {
            destroy_still(st);
            return r;
        }
    }
    return VK_SUCCESS;
}

// The ticks from `from` to `to`, of which the device keeps `stamp_bits` bits.
static double ticks_ns(const LinuxGpuState *st, uint64_t from, uint64_t to) {
    uint64_t mask = st->stamp_bits >= 64u ? ~0ull : (1ull << st->stamp_bits) - 1u;
    return (double)((to - from) & mask) * (double)st->stamp_ns;
}

// Records when the GPU drew the frame in `slot`, once it is done with it.
static void trace_finished(LinuxGpuState *st, FrameSlot *slot) {
    if (!slot->traced || st->pfn_fence_status(st->device, slot->retired) != VK_SUCCESS) return;
    uint64_t seq = slot->traced, ticks[2], clocks[2], deviation;
    slot->traced = 0;
    atomic_fetch_sub(&st->trace->in_flight, 1);
    VkCalibratedTimestampInfo infos[2] = {
        { VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO, NULL, VK_TIME_DOMAIN_DEVICE },
        { VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO, NULL, VK_TIME_DOMAIN_CLOCK_MONOTONIC },
    };
    if (!slot->stamps
        || st->pfn_query_results(st->device, slot->stamps, 0, 2, sizeof(ticks), ticks, sizeof(ticks[0]), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS
        || st->pfn_calibrate(st->device, 2, infos, clocks, &deviation) != VK_SUCCESS) return;
    TimingSlot *timing = trace_slot(st->trace, seq);
    for (uint32_t i = 0; i < 2u; i++) {
        double age_ns = ticks_ns(st, ticks[i], clocks[0]);
        if (age_ns < (double)clocks[1])
            trace_publish(&timing->command[GPU_START_US - SCHEDULED_US + i], seq, (clocks[1] - (uint64_t)age_ns) / 1000u);
    }
}

// Destroys the device and everything made from it. Works after VK_ERROR_DEVICE_LOST too.
static void close_device(LinuxGpuState *st) {
    if (!st->device) return;
    VkDevice d = st->device;
    st->pfn_wait_idle(d);
    destroy_post_targets(st);
    destroy_still(st);
    destroy_swapchain_resources(st);
    if (st->pipe_post_restore) st->pfn_destroy_pipe(d, st->pipe_post_restore, NULL);
    if (st->pipe_post_copy) st->pfn_destroy_pipe(d, st->pipe_post_copy, NULL);
    if (st->pipe_post_blend) st->pfn_destroy_pipe(d, st->pipe_post_blend, NULL);
    if (st->post_pl) st->pfn_destroy_pl(d, st->post_pl, NULL);
    if (st->post_dsl) st->pfn_destroy_dsl(d, st->post_dsl, NULL);
    if (st->post_sampler) st->pfn_destroy_sampler(d, st->post_sampler, NULL);
    if (st->pipe_opaque) st->pfn_destroy_pipe(d, st->pipe_opaque, NULL);
    if (st->pipe_alpha) st->pfn_destroy_pipe(d, st->pipe_alpha, NULL);
    if (st->pipe_alpha_ui) st->pfn_destroy_pipe(d, st->pipe_alpha_ui, NULL);
    if (st->pipe_alpha_paint) st->pfn_destroy_pipe(d, st->pipe_alpha_paint, NULL);
    destroy_mapped_buffer(st, &st->outlines.buf);
    destroy_mapped_buffer(st, &st->images.buf);
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
        FrameSlot *slot = &st->slots[i];
        trace_finished(st, slot);
        if (slot->traced) atomic_fetch_sub(&st->trace->in_flight, 1);
        if (slot->stamps) st->pfn_destroy_queries(d, slot->stamps, NULL);
        destroy_mapped_buffer(st, &slot->instances);
        if (slot->img_avail) st->pfn_destroy_sem(d, slot->img_avail, NULL);
        if (slot->retired) st->pfn_destroy_fence(d, slot->retired, NULL);
        free(slot->shadow);
    }
    if (st->cmd_pool) st->pfn_destroy_cp(d, st->cmd_pool, NULL);
    if (st->pipe_layout) st->pfn_destroy_pl(d, st->pipe_layout, NULL);
    if (st->desc_pool) st->pfn_destroy_dp(d, st->desc_pool, NULL);
    if (st->desc_layout) st->pfn_destroy_dsl(d, st->desc_layout, NULL);
    st->pfn_destroy_device(d, NULL);
    memset(&st->device, 0, sizeof(*st) - offsetof(LinuxGpuState, device));
}

static VkShaderModule load_shader(LinuxGpuState *st, Spirv spv) {
    VkShaderModuleCreateInfo info = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, spv.len, spv.words };
    VkShaderModule mod;
    return st->pfn_create_shader(st->device, &info, NULL, &mod) == VK_SUCCESS ? mod : 0;
}

static int build_pipelines(LinuxGpuState *st, Spirv vert, Spirv frag,
                           int (*build)(LinuxGpuState *, VkShaderModule, VkShaderModule)) {
    VkShaderModule vs = load_shader(st, vert);
    if (!vs) return -1;
    VkShaderModule fs = load_shader(st, frag);
    int result = fs ? build(st, vs, fs) : -1;
    if (fs) st->pfn_destroy_shader(st->device, fs, NULL);
    st->pfn_destroy_shader(st->device, vs, NULL);
    return result;
}

// A new device, with none of the outlines, images or instances an earlier one held.
static VkResult open_device(LinuxGpuState *st) {
    if (!pick_device(st)) return VK_ERROR_INITIALIZATION_FAILED;

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {0};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = st->queue_family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    VkPhysicalDeviceVulkan13Features feat13 = {0};
    feat13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    feat13.synchronization2 = VK_TRUE;
    feat13.dynamicRendering = VK_TRUE;
    const char *dev_exts[2];
    uint32_t ext_count = 0;
    if (st->surface) dev_exts[ext_count++] = "VK_KHR_swapchain";
    const char *clocks = st->surface ? clock_extension(st) : NULL;
    if (clocks) dev_exts[ext_count++] = clocks;
    VkDeviceCreateInfo dci = {0};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &feat13;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = ext_count;
    dci.ppEnabledExtensionNames = dev_exts;
    PFN_vkCreateDevice pfn_create_dev =
        (PFN_vkCreateDevice)vkGetInstanceProcAddr(st->instance, "vkCreateDevice");
    VkResult r = pfn_create_dev(st->phys, &dci, NULL, &st->device);
    if (r != VK_SUCCESS) {
        st->device = NULL;
        return r;
    }
    load_device_procs(st);
    if (clocks) {
        st->pfn_calibrate = (PFN_vkGetCalibratedTimestamps)vkGetDeviceProcAddr(
            st->device, clocks[3] == 'K' ? "vkGetCalibratedTimestampsKHR" : "vkGetCalibratedTimestampsEXT");
    }
    ((PFN_vkGetDeviceQueue)vkGetDeviceProcAddr(st->device, "vkGetDeviceQueue"))(
        st->device, st->queue_family, 0, &st->queue);

    r = create_frame_layout(st);
    if (r == VK_SUCCESS) r = grow_mapped_buffer(st, &st->outlines.buf, 0);
    if (r == VK_SUCCESS) r = grow_mapped_buffer(st, &st->images.buf, 0);
    for (uint32_t i = 0; r == VK_SUCCESS && i < MAX_FRAMES_IN_FLIGHT; i++) {
        r = open_slot(st, &st->slots[i]);
    }
    if (r == VK_SUCCESS) r = pick_format(st);
    if (r != VK_SUCCESS) return r;

    const Spirv post_vert = { k_post_vert_spv, sizeof(k_post_vert_spv) };
    const Spirv post_frag = { k_post_frag_spv, sizeof(k_post_frag_spv) };
    if (build_pipelines(st, st->vert_spv, st->frag_spv, create_graphics_pipelines) != 0 ||
        build_pipelines(st, post_vert, post_frag, create_post_pipelines) != 0) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    return VK_SUCCESS;
}

static void close_surface(LinuxGpuState *st) {
    if (st->surface) st->pfn_destroy_surface(st->instance, st->surface, NULL);
    st->surface = 0;
}

// ============================================================================
// Exported FFI functions (`hling_` prefix)
// ============================================================================

static int keep_spirv(Spirv *out, const void *ptr, uint64_t len, const uint32_t *own, size_t own_len) {
    if (!len || (len == own_len && memcmp(ptr, own, own_len) == 0)) {
        *out = (Spirv){ own, own_len };
        return 0;
    }
    if (len % sizeof(uint32_t)) return -1;
    uint32_t *copy = malloc((size_t)len);
    if (!copy) return -1;
    memcpy(copy, ptr, (size_t)len);
    *out = (Spirv){ copy, (size_t)len };
    return 0;
}

void hling_destroy(void *gpu) {
    LinuxGpuState *st = (LinuxGpuState *)gpu;
    if (!st) return;
    close_device(st);
    if (st->instance) {
        close_surface(st);
        st->pfn_destroy_instance(st->instance, NULL);
    }
    if (st->vert_spv.words != k_uber_vert_spv) free((void *)st->vert_spv.words);
    if (st->frag_spv.words != k_uber_frag_spv) free((void *)st->frag_spv.words);
    trace_release(st->trace);
    free(st);
}

// Opens a device and builds every pipeline from the caller's SPIR-V, or the shaders in this
// archive for matching or empty inputs. Only custom code is copied to rebuild the pipelines after
// a lost device. Null when there is no device that can draw to the surface. With a zero
// `wl_surface_ptr` there is no window, and a lost device is final.
void *hling_create(
    uint64_t wl_display_ptr, uint64_t wl_surface_ptr,
    const uint8_t *vert_spv_ptr, uint64_t vert_spv_len,
    const uint8_t *frag_spv_ptr, uint64_t frag_spv_len)
{
    LinuxGpuState *st = (LinuxGpuState *)calloc(1, sizeof(LinuxGpuState));
    if (!st) return NULL;
    st->wl_display = wl_display_ptr;
    st->wl_surface = wl_surface_ptr;
    st->width = 1u;
    st->height = 1u;
    if (keep_spirv(&st->vert_spv, vert_spv_ptr, vert_spv_len, k_uber_vert_spv, sizeof(k_uber_vert_spv)) != 0
        || keep_spirv(&st->frag_spv, frag_spv_ptr, frag_spv_len, k_uber_frag_spv, sizeof(k_uber_frag_spv)) != 0) {
        hling_destroy(st);
        return NULL;
    }

    VkApplicationInfo app = {0};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "hirsel-ui";
    app.applicationVersion = 1;
    app.pEngineName = "hirsel-ui-vk13";
    app.engineVersion = 1;
    app.apiVersion = VK_MAKE_API_VERSION(0, 1, 3, 0);
    const char *exts[2] = { "VK_KHR_surface", "VK_KHR_wayland_surface" };
    VkInstanceCreateInfo ici = {0};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    if (wl_surface_ptr != 0) {
        ici.enabledExtensionCount = 2;
        ici.ppEnabledExtensionNames = exts;
    }
    if (vkCreateInstance(&ici, NULL, &st->instance) != VK_SUCCESS) {
        st->instance = NULL;
        hling_destroy(st);
        return NULL;
    }
    st->pfn_destroy_instance = (PFN_vkDestroyInstance)vkGetInstanceProcAddr(st->instance, "vkDestroyInstance");
    st->pfn_destroy_surface  = (PFN_vkDestroySurfaceKHR)vkGetInstanceProcAddr(st->instance, "vkDestroySurfaceKHR");
    st->pfn_surf_caps        = (PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)vkGetInstanceProcAddr(st->instance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    st->pfn_surf_fmts        = (PFN_vkGetPhysicalDeviceSurfaceFormatsKHR)vkGetInstanceProcAddr(st->instance, "vkGetPhysicalDeviceSurfaceFormatsKHR");
    st->pfn_surf_modes       = (PFN_vkGetPhysicalDeviceSurfacePresentModesKHR)vkGetInstanceProcAddr(st->instance, "vkGetPhysicalDeviceSurfacePresentModesKHR");

    if ((wl_surface_ptr != 0 && open_surface(st) != VK_SUCCESS) || open_device(st) != VK_SUCCESS) {
        hling_destroy(st);
        return NULL;
    }
    return st;
}

// The next frame is drawn at this size, in pixels.
int32_t hling_resize(void *gpu, uint32_t width, uint32_t height) {
    LinuxGpuState *st = (LinuxGpuState *)gpu;
    if (!st) return -1;
    if (width == 0u) width = 1u;
    if (height == 0u) height = 1u;
    if (st->width != width || st->height != height) st->swap_stale = VK_TRUE;
    st->width = width;
    st->height = height;
    return 0;
}

// `texels` is the whole outline store. Only the words added since the last call are sent.
int32_t hling_upload_outlines(void *gpu, const uint32_t *texels_ptr, uint64_t texels_len) {
    LinuxGpuState *st = (LinuxGpuState *)gpu;
    if (!st || !st->device) return -1;
    return send_words(st, &st->outlines, 1, texels_ptr, texels_len, NULL, 0u);
}

int32_t hling_upload_images(
    void *gpu, const uint32_t *pixels_ptr, uint64_t pixels_len, const uint64_t *edited_ptr, uint64_t edited_len
) {
    LinuxGpuState *st = (LinuxGpuState *)gpu;
    if (!st || !st->device) return -1;
    return send_words(st, &st->images, 2, pixels_ptr, pixels_len, edited_ptr, edited_len);
}

uint64_t hling_uploaded_bytes(void *gpu) {
    LinuxGpuState *st = (LinuxGpuState *)gpu;
    return st ? st->uploaded_bytes : 0u;
}

// Submits a frame for the window, or without one into `still`, which nothing waits for.
static VkResult draw_frame(
    LinuxGpuState *st, VkBool32 windowed,
    const uint32_t *instances_ptr, uint64_t instances_len,
    float viewport_w, float viewport_h, float scale_factor,
    uint32_t bg_rgba)
{
    FrameSlot *slot = &st->slots[st->frame_slot];
    VkResult r = windowed ? VK_SUCCESS : ensure_still(st);
    if (r != VK_SUCCESS) return r;
    r = st->pfn_wait_fences(st->device, 1, &slot->retired, VK_TRUE, ~0ULL);
    if (r == VK_SUCCESS) trace_finished(st, slot);
    if (r == VK_SUCCESS) r = write_instances(st, slot, instances_ptr, instances_len);
    if (r != VK_SUCCESS) return r;
    if (windowed && !st->timing) st->timing = trace_frame(st->trace, st->uploaded_bytes);
    TimingSlot *timing = windowed ? st->timing : NULL;
    if (timing) timing->row[ACQUIRE_START_US] = trace_us();

    // A window nobody can see may never give an image back, and input still has to be read.
    uint32_t img = 0;
    VkResult acquired = !windowed ? VK_SUCCESS : st->pfn_acquire_next(
        st->device, st->swapchain, ACQUIRE_TIMEOUT_NS, slot->img_avail, 0, &img);
    if (timing) timing->row[DRAWABLE_US] = trace_us();
    if (acquired == VK_SUBOPTIMAL_KHR) st->swap_stale = VK_TRUE;
    else if (acquired != VK_SUCCESS) return acquired;

    VkCommandBuffer cmd = slot->cmd;
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    r = st->pfn_begin_cb(cmd, &cbbi);
    if (r != VK_SUCCESS) return r;
    VkBool32 stamped = (timing || !windowed) && slot->stamps;
    slot->untold = VK_FALSE;
    if (stamped) {
        st->pfn_cmd_reset_queries(cmd, slot->stamps, 0, 2);
        st->pfn_cmd_stamp(cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, slot->stamps, 0);
    }
    uint32_t s = st->frame_slot;
    VkBool32 root_ready = !windowed && st->still_ready[s];
    VkBool32 depth_ready = windowed ? st->depth_ready[s] : st->still_ready[s];
    record_scene_passes(
        st, cmd, slot->desc_set,
        windowed ? st->swap_images[img] : st->still[s].image, windowed ? st->swap_views[img] : st->still[s].view,
        root_ready,
        windowed ? st->depth_image[s] : st->still_depth[s], windowed ? st->depth_view[s] : st->still_depth_view[s],
        depth_ready,
        windowed ? st->swap_extent : st->still_extent, st->swap_format,
        instances_ptr, (uint32_t)(instances_len / INSTANCE_WORDS),
        viewport_w, viewport_h, scale_factor, bg_rgba);
    if (windowed) st->depth_ready[s] = VK_TRUE;
    else st->still_ready[s] = VK_TRUE;
    if (windowed) barrier_image(st, cmd, st->swap_images[img], VK_IMAGE_ASPECT_COLOR_BIT,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0);
    if (stamped) st->pfn_cmd_stamp(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, slot->stamps, 1);
    r = st->pfn_end_cb(cmd);
    if (r == VK_SUCCESS) r = st->pfn_reset_fences(st->device, 1, &slot->retired);
    if (r != VK_SUCCESS) return r;

    VkFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si = {0};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount = windowed ? 1u : 0u;
    si.pWaitSemaphores = &slot->img_avail;
    si.pWaitDstStageMask = &wait_stage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    si.signalSemaphoreCount = windowed ? 1u : 0u;
    si.pSignalSemaphores = &st->render_done[img];
    if (timing) {
        timing->row[PRESENTATION_MODE] = st->present_mode == VK_PRESENT_MODE_FIFO_KHR ? 1u : 2u;
        // A frame drawn again for a new swapchain is timed from its last submission alone.
        for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
            if (st->slots[i].traced != timing->row[SEQ]) continue;
            st->slots[i].traced = 0;
            atomic_fetch_sub(&st->trace->in_flight, 1);
        }
        slot->traced = timing->row[SEQ];
        trace_commit(st->trace, timing);
    }
    r = st->pfn_queue_submit(st->queue, 1, &si, slot->retired);
    if (r != VK_SUCCESS) return r;
    if (!windowed) st->last_still_slot = s;
    slot->untold = stamped && !windowed;
    st->frame_slot = (st->frame_slot + 1u) % MAX_FRAMES_IN_FLIGHT;
    if (!windowed) return VK_SUCCESS;

    VkPresentInfoKHR pi = {0};
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &st->render_done[img];
    pi.swapchainCount = 1;
    pi.pSwapchains = &st->swapchain;
    pi.pImageIndices = &img;
    r = st->pfn_present(st->queue, &pi);
    if (r != VK_SUBOPTIMAL_KHR) return r;
    st->swap_stale = VK_TRUE;
    return VK_SUCCESS;
}

static VkResult reopen_surface(LinuxGpuState *st) {
    VkResult r = st->pfn_wait_idle(st->device);
    if (r != VK_SUCCESS) return r;
    destroy_swapchain_resources(st);
    close_surface(st);
    uint32_t built_for = st->swap_format;
    r = open_surface(st);
    if (r == VK_SUCCESS) r = pick_format(st);
    if (r == VK_SUCCESS && st->swap_format != built_for) r = VK_ERROR_DEVICE_LOST;
    return r;
}

static int32_t try_frame(
    LinuxGpuState *st,
    const uint32_t *instances_ptr, uint64_t instances_len,
    float viewport_w, float viewport_h, float scale_factor,
    uint32_t bg_rgba)
{
    for (uint32_t tries = 0; tries < 3u; tries++) {
        VkResult r = VK_SUCCESS;
        if (!st->swapchain || st->swap_stale) {
            r = st->pfn_wait_idle(st->device);
            if (r == VK_SUCCESS) r = create_swapchain_resources(st);
        }
        if (r == VK_SUCCESS) {
            r = draw_frame(st, VK_TRUE, instances_ptr, instances_len, viewport_w, viewport_h, scale_factor, bg_rgba);
        }
        if (r == VK_SUCCESS) {
            st->losses = 0;
            return HLING_SHOWN;
        }
        if (r == VK_TIMEOUT || r == VK_NOT_READY) return HLING_NOT_SHOWN;
        if (r == VK_ERROR_OUT_OF_DATE_KHR) {
            st->swap_stale = VK_TRUE;
            continue;
        }
        if (r != VK_ERROR_SURFACE_LOST_KHR && r != VK_ERROR_DEVICE_LOST) return r;
        if (++st->losses > MAX_LOSSES) return r;
        if (r == VK_ERROR_SURFACE_LOST_KHR) r = reopen_surface(st);
        if (r == VK_ERROR_DEVICE_LOST) {
            close_device(st);
            close_surface(st);
            r = open_surface(st);
            if (r == VK_SUCCESS) r = open_device(st);
            return r == VK_SUCCESS ? HLING_NOT_SHOWN : r;
        }
        if (r != VK_SUCCESS) return r;
    }
    return HLING_NOT_SHOWN;
}

// Draws the scene and hands it to the compositor, or leaves it for `hling_read_frame` when there is
// no window. HLING_NOT_SHOWN means that it did not get there
// but the next frame can: the caller keeps the scene due, and uploads its outlines and images
// again first because a lost device took them along. A negative result is final.
int32_t hling_submit_frame(
    void *gpu,
    const uint32_t *instances_ptr, uint64_t instances_len,
    float viewport_w, float viewport_h, float scale_factor,
    uint32_t bg_rgba)
{
    LinuxGpuState *st = (LinuxGpuState *)gpu;
    if (!st || !st->device) return -1;
    if (!st->surface) {
        return draw_frame(st, VK_FALSE, instances_ptr, instances_len, viewport_w, viewport_h, scale_factor, bg_rgba);
    }
    st->timing = NULL;
    int32_t shown = try_frame(st, instances_ptr, instances_len, viewport_w, viewport_h, scale_factor, bg_rgba);
    // A frame that got nowhere can be a hitch too.
    if (st->timing && !st->timing->row[COMMIT_US])
        trace_detect(st->trace, st->timing->row[SEQ], st->timing->start, trace_us());
    if (shown == HLING_SHOWN && st->trace && st->trace->alone) {
        FrameSlot *last = &st->slots[(st->frame_slot + MAX_FRAMES_IN_FLIGHT - 1u) % MAX_FRAMES_IN_FLIGHT];
        VkResult r = st->pfn_wait_fences(st->device, 1u, &last->retired, VK_TRUE, ~0ULL);
        if (r != VK_SUCCESS) return r;
        trace_finished(st, last);
    }
    return shown;
}

// ---- The frame recorder, which only a traced pump opens ----

// Opens the recorder for a run, all of whose frames it keeps. 0 when it did.
int32_t hling_trace_run(void *gpu, uint64_t frames, uint32_t alone) {
    LinuxGpuState *st = (LinuxGpuState *)gpu;
    if (!st || st->trace || !frames) return -1;
    st->trace = trace_new(st->uploaded_bytes, frames);
    if (!st->trace) return -2;
    st->trace->alone = alone != 0u;
    return 0;
}

// Takes what `hlinw_presented` gave, 5 words per frame.
void hling_trace_shown(void *gpu, const uint64_t *shown, uint64_t words, uint64_t count) {
    LinuxGpuState *st = (LinuxGpuState *)gpu;
    if (!st || !st->trace || count > words / 5u) return;
    for (; count; count--, shown += 5) {
        uint64_t seq = shown[0], display = shown[1];
        if (!seq) continue;
        TimingSlot *timing = trace_slot(st->trace, seq);
        uint64_t start = timing->start;
        trace_publish(&timing->callback, seq, shown[2]);
        if (trace_publish(&timing->display, seq, display)) trace_detect(st->trace, seq, start, display);
        st->refresh_us = shown[3];
        st->nominal_us = shown[4];
        st->refresh_at_us = shown[2];
    }
}

// Starts a turn with the events of its poll. `seen` is 0 when the compositor does not say when a
// frame is on screen.
void hling_trace_begin(void *gpu, const uint32_t *events, uint64_t words, uint64_t count, uint32_t seen) {
    LinuxGpuState *st = (LinuxGpuState *)gpu;
    if (!st || count > words / 8u) return;
    if (!st->trace) {
        st->trace = trace_new(st->uploaded_bytes, 0);
        if (!st->trace) return;
    }
    FrameTrace *t = st->trace;
    t->unseen = !seen;
    for (uint32_t i = 0; st->device && i < MAX_FRAMES_IN_FLIGHT; i++) trace_finished(st, &st->slots[i]);
    trace_begin(t);
    uint64_t now = t->pending[POLL_US];
    if (now - st->refresh_at_us < 250000u) t->pending[REFRESH_US] = st->refresh_us;
    t->pending[NOMINAL_US] = st->nominal_us;
    uint64_t now_ms = now / 1000u;
    for (uint64_t i = 0; i < count; i++) {
        const uint32_t *ev = events + 8u * i;
        // Wayland gives milliseconds of a clock it does not name. It is CLOCK_MONOTONIC wherever
        // the times come from libinput; one that is not from the last seconds is another clock's.
        uint32_t age = (uint32_t)now_ms - ev[6];
        trace_input(t, ev[0], ev[6] && age < 5000u ? (now_ms - age) * 1000u : 0u);
    }
}

// The number the recorder will give the next frame, or 0 when nothing is recorded.
uint64_t hling_trace_next(void *gpu) {
    LinuxGpuState *st = (LinuxGpuState *)gpu;
    return st && st->trace ? st->trace->frames + 1u : 0u;
}

void hling_trace_mark(void *gpu, uint32_t phase, uint64_t layout, uint64_t paint, uint64_t reuse) {
    LinuxGpuState *st = (LinuxGpuState *)gpu;
    if (st && st->trace) trace_mark(st->trace, phase, layout, paint, reuse);
}

void hling_trace_work(void *gpu, uint64_t views, uint64_t glyphs) {
    LinuxGpuState *st = (LinuxGpuState *)gpu;
    if (!st || !st->trace) return;
    st->trace->pending[VIEW_CALLS] = views;
    st->trace->pending[SHAPED_GLYPHS] = glyphs;
}

void hling_trace_detail(void *gpu, uint32_t kind) {
    LinuxGpuState *st = (LinuxGpuState *)gpu;
    if (st && st->trace) trace_detail(st->trace, kind, trace_us());
}

// How many bytes `hling_trace_read` may need.
uint64_t hling_trace_size(void *gpu) {
    LinuxGpuState *st = (LinuxGpuState *)gpu;
    return st ? trace_size(st->trace) : 0u;
}

uint32_t hling_trace_read(void *gpu, uint8_t *out, uint64_t cap, uint32_t frozen) {
    LinuxGpuState *st = (LinuxGpuState *)gpu;
    if (!st || !st->trace) return 0u;
    for (uint32_t i = 0; st->device && i < MAX_FRAMES_IN_FLIGHT; i++) trace_finished(st, &st->slots[i]);
    return trace_dump(st->trace, out, cap, (int)frozen);
}

// Waits for the frame last drawn without a window, and copies it out.
int32_t hling_read_frame(void *gpu, uint8_t *out_rgba_ptr, uint64_t out_rgba_len) {
    LinuxGpuState *st = (LinuxGpuState *)gpu;
    if (!st || !st->device || !st->still_depth_view[0]) return -1;
    VkImage src_img = st->still[st->last_still_slot].image;
    VkExtent2D ext = st->still_extent;
    uint64_t byte_len = (uint64_t)ext.width * (uint64_t)ext.height * 4u;
    if (out_rgba_len < byte_len) return -2;

    MappedBuffer stage = {0};
    VkResult r = st->pfn_wait_idle(st->device);
    if (r == VK_SUCCESS) r = grow_mapped_buffer(st, &stage, byte_len);
    if (r != VK_SUCCESS) return r;

    FrameSlot *slot = &st->slots[st->frame_slot];
    VkCommandBuffer cmd = slot->cmd;
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    r = st->pfn_begin_cb(cmd, &cbbi);
    if (r == VK_SUCCESS) {
        barrier_image(st, cmd, src_img, VK_IMAGE_ASPECT_COLOR_BIT,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        VkBufferImageCopy reg = {0};
        reg.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        reg.imageSubresource.layerCount = 1u;
        reg.imageExtent.width = ext.width;
        reg.imageExtent.height = ext.height;
        reg.imageExtent.depth = 1u;
        st->pfn_cmd_copy_img_to_buf(cmd, src_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, stage.buffer, 1u, &reg);
        barrier_image(st, cmd, src_img, VK_IMAGE_ASPECT_COLOR_BIT,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_PIPELINE_STAGE_2_TRANSFER_BIT, 0,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        r = st->pfn_end_cb(cmd);
    }
    if (r == VK_SUCCESS) r = st->pfn_reset_fences(st->device, 1, &slot->retired);
    VkSubmitInfo si = {0};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1u;
    si.pCommandBuffers = &cmd;
    if (r == VK_SUCCESS) r = st->pfn_queue_submit(st->queue, 1u, &si, slot->retired);
    if (r == VK_SUCCESS) r = st->pfn_wait_fences(st->device, 1u, &slot->retired, VK_TRUE, ~0ULL);
    if (r == VK_SUCCESS) memcpy(out_rgba_ptr, stage.mapped, (size_t)byte_len);
    destroy_mapped_buffer(st, &stage);
    if (r != VK_SUCCESS) return r;

    if (st->swap_format == VK_FORMAT_B8G8R8A8_UNORM || st->swap_format == VK_FORMAT_B8G8R8A8_SRGB) {
        for (uint64_t i = 0; i < byte_len; i += 4u) {
            uint8_t tmp = out_rgba_ptr[i];
            out_rgba_ptr[i] = out_rgba_ptr[i + 2u];
            out_rgba_ptr[i + 2u] = tmp;
        }
    }
    return 0;
}

// Waits until the next frame can be written without waiting. 1 when it was not so already.
int32_t hling_make_room(void *gpu) {
    LinuxGpuState *st = (LinuxGpuState *)gpu;
    if (!st || !st->device) return -1;
    VkFence retired = st->slots[st->frame_slot].retired;
    if (st->pfn_fence_status(st->device, retired) == VK_SUCCESS) return 0;
    VkResult r = st->pfn_wait_fences(st->device, 1, &retired, VK_TRUE, ~0ULL);
    return r == VK_SUCCESS ? 1 : r;
}

// How long the GPU took over the windowless frame the next one is written over, once: 0 when it
// was told before, is not done, or cannot be told.
uint64_t hling_drawn_ns(void *gpu) {
    LinuxGpuState *st = (LinuxGpuState *)gpu;
    if (!st || !st->device) return 0u;
    FrameSlot *slot = &st->slots[st->frame_slot];
    uint64_t ticks[2];
    if (!slot->untold || st->pfn_fence_status(st->device, slot->retired) != VK_SUCCESS) return 0u;
    slot->untold = VK_FALSE;
    if (st->pfn_query_results(st->device, slot->stamps, 0, 2, sizeof(ticks), ticks, sizeof(ticks[0]), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return 0u;
    return (uint64_t)ticks_ns(st, ticks[0], ticks[1]);
}

// Writes the names of the device and its driver, and says how long they are.
uint32_t hling_describe(void *gpu, uint8_t *out, uint64_t cap) {
    LinuxGpuState *st = (LinuxGpuState *)gpu;
    PFN_vkGetPhysicalDeviceProperties2 pfn_props = !st || !st->phys ? NULL
        : (PFN_vkGetPhysicalDeviceProperties2)vkGetInstanceProcAddr(st->instance, "vkGetPhysicalDeviceProperties2");
    if (!pfn_props) return 0u;
    VkPhysicalDeviceDriverProperties driver = {0};
    driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
    VkPhysicalDeviceProperties2 props = {0};
    props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    props.pNext = &driver;
    pfn_props(st->phys, &props);
    int n = snprintf((char *)out, (size_t)cap, "%s, %s %s", props.properties.deviceName, driver.driverName, driver.driverInfo);
    if (n < 0 || cap == 0u) return 0u;
    return (uint64_t)n < cap ? (uint32_t)n : (uint32_t)(cap - 1u);
}

int32_t hling_wake_pump(uint64_t wake_fd) {
    int fd = (int)(uint32_t)wake_fd;
    if (fd < 0) return -1;
    uint64_t one = 1u;
    ssize_t rc = write(fd, &one, sizeof(one));
    return (rc == (ssize_t)sizeof(one)) ? 0 : -1;
}
