/* The computation with Vulkan, through nothing but the public functions of the adapter
 * and Vulkan's own. Also an example of how an application brings its shaders. */
#include "aios/backends/vulkan.h"
#include "kernels.h"
#include "kernel_spv.h"
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CALLS(F) F(vkCreateShaderModule) F(vkDestroyShaderModule) F(vkCreateDescriptorSetLayout) F(vkDestroyDescriptorSetLayout) \
    F(vkCreatePipelineLayout) F(vkDestroyPipelineLayout) F(vkCreateComputePipelines) F(vkDestroyPipeline) \
    F(vkCreateDescriptorPool) F(vkDestroyDescriptorPool) F(vkAllocateDescriptorSets) F(vkUpdateDescriptorSets) \
    F(vkCreateCommandPool) F(vkDestroyCommandPool) F(vkAllocateCommandBuffers) F(vkBeginCommandBuffer) F(vkEndCommandBuffer) \
    F(vkCmdBindPipeline) F(vkCmdBindDescriptorSets) F(vkCmdPushConstants) F(vkCmdDispatch) F(vkCmdPipelineBarrier) \
    F(vkCreateQueryPool) F(vkDestroyQueryPool) F(vkCmdResetQueryPool) F(vkCmdWriteTimestamp) F(vkGetQueryPoolResults)
/* Of the adapter, found in it, so that this program can do without. */
typedef struct {
    int (*handles)(aios_vulkan *,uint32_t,void **,void **,void **);
    int (*describe)(aios_vulkan *,uint32_t,aios_vulkan_device *);
    int (*submit)(aios_vulkan *,uint32_t,aios_native,const void *,uint32_t,aios_native *);
} adapter_calls;
typedef struct {
    adapter_calls aios;aios_vulkan *adapter;uint32_t device;VkDevice d;
#define FIELD(name) PFN_##name name;
    CALLS(FIELD)
#undef FIELD
    VkShaderModule module;VkDescriptorSetLayout set_layout;VkPipelineLayout layout;VkPipeline pipeline;
    VkDescriptorPool sets;VkDescriptorSet set;VkCommandPool pool;VkCommandBuffer commands;VkQueryPool times;
    float period;uint32_t bits;
} work;

static void close_kernel(void *kernel) {
    work *w=kernel;
    if(w->times)w->vkDestroyQueryPool(w->d,w->times,NULL);
    if(w->pool)w->vkDestroyCommandPool(w->d,w->pool,NULL);
    if(w->sets)w->vkDestroyDescriptorPool(w->d,w->sets,NULL);
    if(w->pipeline)w->vkDestroyPipeline(w->d,w->pipeline,NULL);
    if(w->layout)w->vkDestroyPipelineLayout(w->d,w->layout,NULL);
    if(w->set_layout)w->vkDestroyDescriptorSetLayout(w->d,w->set_layout,NULL);
    if(w->module)w->vkDestroyShaderModule(w->d,w->module,NULL);
    free(w);
}
static int no(work *w,char *why,size_t size,const char *what,int code) {
    (void)snprintf(why,size,"%s (VkResult %d)",what,code);
    if(w)close_kernel(w);
    return AIOS_REFUSED;
}
static int open_kernel(const aios_backend_loaded *loaded,void *adapter,uint32_t device,uint32_t engine,void **out,char *why,size_t size) {
    void *instance,*physical,*logical,*f;PFN_vkGetInstanceProcAddr get;PFN_vkGetDeviceProcAddr of;
    aios_vulkan_device about;
    void *l=dlopen("libvulkan.so.1",RTLD_NOW|RTLD_LOCAL);
    if(!l || !(f=dlsym(l,"vkGetInstanceProcAddr")))return no(NULL,why,size,"no loader",0);
    memcpy(&get,&f,sizeof(f));
    void *a[3]={aios_backend_symbol(loaded,"aios_vulkan_handles"),aios_backend_symbol(loaded,"aios_vulkan_describe"),aios_backend_symbol(loaded,"aios_vulkan_submit")};
    adapter_calls aios;_Static_assert(sizeof(a)==sizeof(aios),"one pointer each");memcpy(&aios,a,sizeof(a));
    if(!a[0] || !a[1] || !a[2])return no(NULL,why,size,"another adapter",0);
    int rc=aios.handles(adapter,device,&instance,&physical,&logical);if(rc!=AIOS_OK)return rc;
    if((rc=aios.describe(adapter,device,&about))!=AIOS_OK)return rc;
    of=(PFN_vkGetDeviceProcAddr)get(instance,"vkGetDeviceProcAddr");
    if(!of)return no(NULL,why,size,"no functions of the device",0);
    work *w=calloc(1,sizeof(*w));if(!w)return AIOS_NOMEM;
    w->aios=aios;w->adapter=adapter;w->device=device;w->d=logical;
    int missing=0;
#define LOAD(name) w->name=(PFN_##name)of(w->d,#name);missing|=!w->name;
    CALLS(LOAD)
#undef LOAD
    if(missing){free(w);return no(NULL,why,size,"functions are missing",0);}
    PFN_vkGetPhysicalDeviceProperties properties=(PFN_vkGetPhysicalDeviceProperties)get(instance,"vkGetPhysicalDeviceProperties");
    PFN_vkGetPhysicalDeviceQueueFamilyProperties families=(PFN_vkGetPhysicalDeviceQueueFamilyProperties)get(instance,"vkGetPhysicalDeviceQueueFamilyProperties");
    VkPhysicalDeviceProperties p;VkQueueFamilyProperties family[32];uint32_t n=32;
    properties(physical,&p);families(physical,&n,family);
    w->period=p.limits.timestampPeriod;w->bits=about.family[engine]<n?family[about.family[engine]].timestampValidBits:0;

    VkShaderModuleCreateInfo m={.sType=VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,.codeSize=sizeof(kernel_spv),.pCode=kernel_spv};
    VkDescriptorSetLayoutBinding b={0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,NULL};
    VkDescriptorSetLayoutCreateInfo s={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,.bindingCount=1,.pBindings=&b};
    VkPushConstantRange range={VK_SHADER_STAGE_COMPUTE_BIT,0,8};
    VkResult r=w->vkCreateShaderModule(w->d,&m,NULL,&w->module);
    if(!r)r=w->vkCreateDescriptorSetLayout(w->d,&s,NULL,&w->set_layout);
    VkPipelineLayoutCreateInfo k={.sType=VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,.setLayoutCount=1,.pSetLayouts=&w->set_layout,
        .pushConstantRangeCount=1,.pPushConstantRanges=&range};
    if(!r)r=w->vkCreatePipelineLayout(w->d,&k,NULL,&w->layout);
    VkComputePipelineCreateInfo c={.sType=VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,.layout=w->layout,
        .stage={.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,.stage=VK_SHADER_STAGE_COMPUTE_BIT,.module=w->module,.pName="main"}};
    if(!r)r=w->vkCreateComputePipelines(w->d,VK_NULL_HANDLE,1,&c,NULL,&w->pipeline);
    VkDescriptorPoolSize z={VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1};
    VkDescriptorPoolCreateInfo q={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,.maxSets=1,.poolSizeCount=1,.pPoolSizes=&z};
    if(!r)r=w->vkCreateDescriptorPool(w->d,&q,NULL,&w->sets);
    VkDescriptorSetAllocateInfo sa={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,.descriptorPool=w->sets,.descriptorSetCount=1,.pSetLayouts=&w->set_layout};
    if(!r)r=w->vkAllocateDescriptorSets(w->d,&sa,&w->set);
    VkCommandPoolCreateInfo o={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,.queueFamilyIndex=about.family[engine]};
    if(!r)r=w->vkCreateCommandPool(w->d,&o,NULL,&w->pool);
    VkCommandBufferAllocateInfo g={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=w->pool,.commandBufferCount=1};
    if(!r)r=w->vkAllocateCommandBuffers(w->d,&g,&w->commands);
    VkQueryPoolCreateInfo t={.sType=VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,.queryType=VK_QUERY_TYPE_TIMESTAMP,.queryCount=2};
    if(!r && w->bits)r=w->vkCreateQueryPool(w->d,&t,NULL,&w->times);
    if(r)return no(w,why,size,"the pipeline cannot be made",(int)r);
    *out=w;return AIOS_OK;
}
/* One at a time: the set and the commands are written anew. */
static int submit(void *kernel,aios_native queue,aios_native memory,uint32_t count,uint32_t rounds,aios_native *fence) {
    work *w=kernel;const uint32_t sizes[2]={count,rounds};
    VkDescriptorBufferInfo b={(VkBuffer)(uintptr_t)memory.word[0],0,(VkDeviceSize)count*4};
    VkWriteDescriptorSet s={.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,.dstSet=w->set,.descriptorCount=1,
        .descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,.pBufferInfo=&b};
    w->vkUpdateDescriptorSets(w->d,1,&s,0,NULL);
    VkCommandBufferBeginInfo i={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if(w->vkBeginCommandBuffer(w->commands,&i)!=VK_SUCCESS)return AIOS_NOMEM;
    /* The copy before it carries its barrier; so does this for what comes after. */
    if(w->times){w->vkCmdResetQueryPool(w->commands,w->times,0,2);w->vkCmdWriteTimestamp(w->commands,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,w->times,0);}
    w->vkCmdBindPipeline(w->commands,VK_PIPELINE_BIND_POINT_COMPUTE,w->pipeline);
    w->vkCmdBindDescriptorSets(w->commands,VK_PIPELINE_BIND_POINT_COMPUTE,w->layout,0,1,&w->set,0,NULL);
    w->vkCmdPushConstants(w->commands,w->layout,VK_SHADER_STAGE_COMPUTE_BIT,0,8,sizes);
    w->vkCmdDispatch(w->commands,(count+63)/64,1,1);
    if(w->times)w->vkCmdWriteTimestamp(w->commands,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,w->times,1);
    VkMemoryBarrier m={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER,.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT,
        .dstAccessMask=VK_ACCESS_HOST_READ_BIT|VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT};
    w->vkCmdPipelineBarrier(w->commands,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_HOST_BIT|VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&m,0,NULL,0,NULL);
    if(w->vkEndCommandBuffer(w->commands)!=VK_SUCCESS)return AIOS_NOMEM;
    VkSubmitInfo u={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&w->commands};
    return w->aios.submit(w->adapter,w->device,queue,&u,1,fence);
}
static uint64_t device_ns(void *kernel) {
    work *w=kernel;uint64_t t[2]={0,0};
    if(!w->times || w->vkGetQueryPoolResults(w->d,w->times,0,2,sizeof(t),t,sizeof(t[0]),VK_QUERY_RESULT_64_BIT)!=VK_SUCCESS)return 0;
    const uint64_t mask=w->bits>=64?UINT64_MAX:(UINT64_C(1)<<w->bits)-1;
    return (uint64_t)((double)((t[1]-t[0])&mask)*(double)w->period);
}
const device_kernel kernel_vulkan={"vulkan",open_kernel,submit,device_ns,close_kernel};
