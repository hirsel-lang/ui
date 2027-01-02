#define VK_USE_PLATFORM_ANDROID_KHR
#include <android/bitmap.h>
#include <android/native_window_jni.h>
#include <android/log.h>
#include <vulkan/vulkan.h>
#include <jni.h>
#include <stdlib.h>
#include <string.h>
#include "../bridge.h"

typedef struct {
    ANativeWindow *window;
    VkInstance instance;
    VkSurfaceKHR surface;
    VkDevice device;
    VkQueue queue;
    VkSwapchainKHR swapchain;
    VkBuffer pixels;
    VkDeviceMemory memory;
    void *mapped;
    VkCommandPool pool;
    VkCommandBuffer command;
    VkSemaphore ready;
    VkImage *images;
    VkExtent2D size;
    VkFormat format;
} Screen;

static void destroy(Screen *s) {
    if (!s) return;
    if (s->device) {
        vkDeviceWaitIdle(s->device);
        if (s->mapped) vkUnmapMemory(s->device, s->memory);
        vkDestroySemaphore(s->device, s->ready, NULL);
        vkDestroyCommandPool(s->device, s->pool, NULL);
        vkDestroyBuffer(s->device, s->pixels, NULL);
        vkFreeMemory(s->device, s->memory, NULL);
        vkDestroySwapchainKHR(s->device, s->swapchain, NULL);
        vkDestroyDevice(s->device, NULL);
    }
    if (s->surface) vkDestroySurfaceKHR(s->instance, s->surface, NULL);
    if (s->instance) vkDestroyInstance(s->instance, NULL);
    if (s->window) ANativeWindow_release(s->window);
    free(s->images);
    free(s);
}

#define SETUP_FAILED() do { __android_log_print(ANDROID_LOG_ERROR, "HirselNotes", "surface setup failed at %d", __LINE__); goto fail; } while (0)
#define CHECK(call) do { VkResult r = (call); if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) { \
    __android_log_print(ANDROID_LOG_ERROR, "HirselNotes", "%s returned %d", #call, r); goto fail; } } while (0)

JNIEXPORT jlong JNICALL Java_ai_hirsel_notes_Notes_openSurface(JNIEnv *env, jobject self, jobject surface) {
    Screen *s = calloc(1,sizeof(Screen));
    if (!s) return 0;
    s->window = ANativeWindow_fromSurface(env,surface);
    if (!s->window) SETUP_FAILED();
    const char *extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME,VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
    VkApplicationInfo app = {.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,.pApplicationName="Notes",
        .apiVersion=VK_API_VERSION_1_1};
    VkInstanceCreateInfo info = {.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,.pApplicationInfo=&app,
        .enabledExtensionCount=2,.ppEnabledExtensionNames=extensions};
    CHECK(vkCreateInstance(&info,NULL,&s->instance));
    VkAndroidSurfaceCreateInfoKHR surfaceInfo = {.sType=VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,.window=s->window};
    CHECK(vkCreateAndroidSurfaceKHR(s->instance,&surfaceInfo,NULL,&s->surface));
    uint32_t count=0;
    CHECK(vkEnumeratePhysicalDevices(s->instance,&count,NULL));
    if (!count) {
        __android_log_print(ANDROID_LOG_ERROR,"HirselNotes","No Vulkan devices");
        goto fail;
    }
    VkPhysicalDevice gpu;
    count=1;
    VkResult found=vkEnumeratePhysicalDevices(s->instance,&count,&gpu);
    if ((found!=VK_SUCCESS && found!=VK_INCOMPLETE) || !count) {
        __android_log_print(ANDROID_LOG_ERROR,"HirselNotes","Device lookup %d, count %u",found,count);
        goto fail;
    }
    VkQueueFamilyProperties families[32];
    count=32;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu,&count,families);
    uint32_t family=0;
    for (;family<count;family++) {
        VkBool32 supported;
        CHECK(vkGetPhysicalDeviceSurfaceSupportKHR(gpu,family,s->surface,&supported));
        if (supported && (families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) break;
    }
    if (family==count) SETUP_FAILED();
    float priority=1;
    VkDeviceQueueCreateInfo q={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex=family,.queueCount=1,.pQueuePriorities=&priority};
    const char *swap=VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceCreateInfo d={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.queueCreateInfoCount=1,
        .pQueueCreateInfos=&q,.enabledExtensionCount=1,.ppEnabledExtensionNames=&swap};
    CHECK(vkCreateDevice(gpu,&d,NULL,&s->device));
    vkGetDeviceQueue(s->device,family,0,&s->queue);
    VkSurfaceCapabilitiesKHR caps;
    CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu,s->surface,&caps));
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) SETUP_FAILED();
    VkSurfaceFormatKHR formats[64];
    count=64;
    CHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu,s->surface,&count,formats));
    uint32_t i=0;
    while (i<count && formats[i].format!=VK_FORMAT_R8G8B8A8_UNORM) ++i;
    if (i==count) SETUP_FAILED();
    s->format=formats[i].format;
    if (!(caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)) SETUP_FAILED();
    s->size=caps.currentExtent;
    VkSwapchainCreateInfoKHR sc={.sType=VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,.surface=s->surface,
        .minImageCount=caps.minImageCount,.imageFormat=s->format,.imageColorSpace=formats[i].colorSpace,
        .imageExtent=s->size,.imageArrayLayers=1,.imageUsage=VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .imageSharingMode=VK_SHARING_MODE_EXCLUSIVE,.preTransform=VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
        .compositeAlpha=(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ?
          VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
        .presentMode=VK_PRESENT_MODE_FIFO_KHR,.clipped=VK_TRUE};
    CHECK(vkCreateSwapchainKHR(s->device,&sc,NULL,&s->swapchain));
    CHECK(vkGetSwapchainImagesKHR(s->device,s->swapchain,&count,NULL));
    s->images=calloc(count,sizeof(VkImage));
    if (!s->images) SETUP_FAILED();
    CHECK(vkGetSwapchainImagesKHR(s->device,s->swapchain,&count,s->images));
    VkBufferCreateInfo b={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.size=4ull*s->size.width*s->size.height,
        .usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT,.sharingMode=VK_SHARING_MODE_EXCLUSIVE};
    CHECK(vkCreateBuffer(s->device,&b,NULL,&s->pixels));
    VkMemoryRequirements req;
    VkPhysicalDeviceMemoryProperties props;
    vkGetBufferMemoryRequirements(s->device,s->pixels,&req);
    vkGetPhysicalDeviceMemoryProperties(gpu,&props);
    VkMemoryPropertyFlags needed=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (i=0;i<props.memoryTypeCount;i++) {
        if ((req.memoryTypeBits&(1u<<i)) && (props.memoryTypes[i].propertyFlags&needed)==needed) break;
    }
    if (i==props.memoryTypeCount) SETUP_FAILED();
    VkMemoryAllocateInfo a={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.allocationSize=req.size,.memoryTypeIndex=i};
    CHECK(vkAllocateMemory(s->device,&a,NULL,&s->memory));
    CHECK(vkBindBufferMemory(s->device,s->pixels,s->memory,0));
    CHECK(vkMapMemory(s->device,s->memory,0,req.size,0,&s->mapped));
    VkCommandPoolCreateInfo pool={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,.queueFamilyIndex=family};
    CHECK(vkCreateCommandPool(s->device,&pool,NULL,&s->pool));
    VkCommandBufferAllocateInfo cmd={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool=s->pool,.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY,.commandBufferCount=1};
    CHECK(vkAllocateCommandBuffers(s->device,&cmd,&s->command));
    VkSemaphoreCreateInfo sem={.sType=VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    CHECK(vkCreateSemaphore(s->device,&sem,NULL,&s->ready));
    return (jlong)(intptr_t)s;
fail:
    destroy(s);
    return 0;
}

JNIEXPORT void JNICALL Java_ai_hirsel_notes_Notes_closeSurface(JNIEnv *env,jobject self,jlong ptr) {
    destroy((Screen *)(intptr_t)ptr);
}

JNIEXPORT jboolean JNICALL Java_ai_hirsel_notes_Notes_drawFrame(JNIEnv *env,jobject self,jlong ptr,jobject bitmap) {
    Screen *s=(Screen *)(intptr_t)ptr;
    AndroidBitmapInfo info;
    void *pixels;
    if (!s || AndroidBitmap_getInfo(env,bitmap,&info) || info.width!=s->size.width ||
        info.height!=s->size.height || info.format!=ANDROID_BITMAP_FORMAT_RGBA_8888 ||
        AndroidBitmap_lockPixels(env,bitmap,&pixels)) return JNI_FALSE;
    size_t row=info.width*4;
    for (size_t y=0;y<info.height;y++) memcpy((char *)s->mapped+y*row,(char *)pixels+y*info.stride,row);
    AndroidBitmap_unlockPixels(env,bitmap);
    uint32_t index;
    CHECK(vkAcquireNextImageKHR(s->device,s->swapchain,500000000,s->ready,VK_NULL_HANDLE,&index));
    CHECK(vkResetCommandBuffer(s->command,0));
    VkCommandBufferBeginInfo begin={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    CHECK(vkBeginCommandBuffer(s->command,&begin));
    VkImageMemoryBarrier barrier={.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .image=s->images[index],.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,
        .dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
    vkCmdPipelineBarrier(s->command,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,
                         0,NULL,0,NULL,1,&barrier);
    VkBufferImageCopy copy={.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},.imageExtent={info.width,info.height,1}};
    vkCmdCopyBufferToImage(s->command,s->pixels,s->images[index],VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&copy);
    barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask=0;
    barrier.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    vkCmdPipelineBarrier(s->command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,0,
                         0,NULL,0,NULL,1,&barrier);
    CHECK(vkEndCommandBuffer(s->command));
    VkPipelineStageFlags stage=VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo submit={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.waitSemaphoreCount=1,.pWaitSemaphores=&s->ready,
        .pWaitDstStageMask=&stage,.commandBufferCount=1,.pCommandBuffers=&s->command};
    CHECK(vkQueueSubmit(s->queue,1,&submit,VK_NULL_HANDLE));
    CHECK(vkQueueWaitIdle(s->queue));
    VkPresentInfoKHR present={.sType=VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,.swapchainCount=1,
        .pSwapchains=&s->swapchain,.pImageIndices=&index};
    CHECK(vkQueuePresentKHR(s->queue,&present));
    return JNI_TRUE;
fail:
    return JNI_FALSE;
}

JNIEXPORT jbyteArray JNICALL Java_ai_hirsel_notes_Notes_turn(JNIEnv *env,jobject self,jstring path,jbyteArray input) {
    uint8_t frame[NOTES_FRAME_CAPACITY], draft[4096];
    jsize n=(*env)->GetArrayLength(env,input);
    if(n>sizeof(draft))return NULL;
    (*env)->GetByteArrayRegion(env,input,0,n,(jbyte *)draft);
    const char *dir=(*env)->GetStringUTFChars(env,path,NULL);
    if (!dir) return NULL;
    size_t size=0;
    int rc=notes_turn(dir,draft,n,frame,&size);
    (*env)->ReleaseStringUTFChars(env,path,dir);
    if (rc) { __android_log_print(ANDROID_LOG_ERROR,"HirselNotes","turn failed %d",rc); return NULL; }
    jbyteArray result=(*env)->NewByteArray(env,size);
    if (result) (*env)->SetByteArrayRegion(env,result,0,size,(jbyte *)frame);
    return result;
}
