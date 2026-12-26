/* vksets <driver .so> <frames> <draws> [0: no pause, 1: BEGIN/END with a pause for the reader]
 * A Vulkan program without DXVK, straight on the driver: descriptor sets (written one by one, by template, pushed), render
 * passes, secondary command buffers, draws in lists, dynamic states, copies. Direct3D 12 (vkd3d), OpenGL (Zink) and Vulkan
 * games record this way; DXVK 3 uses descriptor buffers and none of it. Nothing is submitted: only the recording counts. */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "vksets_vert.h"
#include "vksets_frag.h"

#define FUNCS(X) X(GetDeviceQueue) X(CreateBuffer) X(CreateImage) X(CreateImageView) X(CreateBufferView) X(CreateSampler) X(AllocateMemory) X(MapMemory) \
    X(BindBufferMemory) X(BindImageMemory) X(GetBufferMemoryRequirements) X(GetImageMemoryRequirements) X(CreateShaderModule) \
    X(CreateDescriptorSetLayout) X(CreatePipelineLayout) X(CreateDescriptorPool) X(ResetDescriptorPool) X(AllocateDescriptorSets) \
    X(FreeDescriptorSets) X(UpdateDescriptorSets) X(CreateDescriptorUpdateTemplate) X(UpdateDescriptorSetWithTemplate) X(CreateRenderPass) \
    X(CreateFramebuffer) X(CreateGraphicsPipelines) X(CreateComputePipelines) X(CreateCommandPool) X(ResetCommandPool) X(AllocateCommandBuffers) \
    X(BeginCommandBuffer) X(EndCommandBuffer) X(CmdBeginRenderPass) X(CmdNextSubpass) X(CmdEndRenderPass) X(CmdExecuteCommands) X(CmdBindPipeline) \
    X(CmdBindDescriptorSets) X(CmdBindVertexBuffers) X(CmdBindIndexBuffer) X(CmdPushConstants) X(CmdDraw) X(CmdDrawIndexed) \
    X(CmdDrawIndexedIndirect) X(CmdSetViewport) X(CmdSetScissor) X(CmdSetBlendConstants) X(CmdSetStencilReference) X(CmdSetCullMode) \
    X(CmdSetDepthTestEnable) X(CmdSetDepthWriteEnable) X(CmdSetDepthCompareOp) X(CmdSetPrimitiveTopology) X(CmdSetFrontFace) \
    X(CmdPipelineBarrier) X(CmdCopyBuffer) X(CmdCopyBufferToImage) X(CmdCopyImage) X(CmdCopyImageToBuffer) X(CmdBlitImage) X(CmdResolveImage) \
    X(CmdUpdateBuffer) X(CmdFillBuffer) X(CreateQueryPool) X(CmdResetQueryPool) X(CmdBeginQuery) X(CmdEndQuery) X(CmdWriteTimestamp) \
    X(CmdCopyQueryPoolResults) X(CmdClearAttachments) X(DeviceWaitIdle)
#define OPTIONAL(X) X(CmdDrawMultiIndexedEXT) X(CmdDrawMultiEXT) X(CmdPushDescriptorSetKHR) X(CmdPushDescriptorSetWithTemplateKHR) X(CmdSetVertexInputEXT) \
    X(CmdSetColorWriteMaskEXT) X(CmdSetColorBlendEnableEXT) X(CmdSetColorBlendEquationEXT)
#define D(f) static PFN_vk##f f;
FUNCS( D ) OPTIONAL( D )
static VkDevice dev;
static VkPhysicalDeviceMemoryProperties mp;
#define OK(x) do { VkResult r_ = (x); if (r_) { printf( "%s: %d\n", #x, r_ ); exit( 1 ); } } while (0)

static VkDeviceMemory memory( VkMemoryRequirements q, int host )
{
    VkMemoryAllocateInfo a = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO }; VkDeviceMemory m; uint32_t i;
    for (i = 0; i < mp.memoryTypeCount; i++)
        if ((q.memoryTypeBits >> i & 1) && (!host || (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))) break;
    a.allocationSize = q.size; a.memoryTypeIndex = i;
    OK( AllocateMemory( dev, &a, 0, &m ) );
    return m;
}
static VkBuffer buffer( VkDeviceSize size )
{
    VkBufferCreateInfo c = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO }; VkBuffer b; VkMemoryRequirements q;
    c.size = size; c.usage = 0x1ff;
    OK( CreateBuffer( dev, &c, 0, &b ) ); GetBufferMemoryRequirements( dev, b, &q ); OK( BindBufferMemory( dev, b, memory( q, 1 ), 0 ) );
    return b;
}
static VkImage image( VkFormat f, int size, int mips, int samples, VkImageUsageFlags usage, VkImageView *view )
{
    VkImageCreateInfo c = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO }; VkImage im; VkMemoryRequirements q;
    VkImageViewCreateInfo v = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    c.imageType = VK_IMAGE_TYPE_2D; c.format = f; c.extent = (VkExtent3D){ size, size, 1 }; c.mipLevels = mips; c.arrayLayers = 1; c.samples = samples; c.usage = usage;
    OK( CreateImage( dev, &c, 0, &im ) ); GetImageMemoryRequirements( dev, im, &q ); OK( BindImageMemory( dev, im, memory( q, 0 ), 0 ) );
    v.image = im; v.viewType = VK_IMAGE_VIEW_TYPE_2D; v.format = f;
    v.subresourceRange = (VkImageSubresourceRange){ f == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1 };
    OK( CreateImageView( dev, &v, 0, view ) );
    return im;
}

typedef struct { VkDescriptorBufferInfo ub[2]; VkDescriptorImageInfo tex[4]; } tdata;
static VkDescriptorSetLayout sl[2], pl;
static VkPipelineLayout lay, playout;
static VkPipeline gpipe[8], ppipe;
static VkDescriptorUpdateTemplate tmpl, ptmpl;
static VkBuffer ub, vb, ib, staging, qb;
static VkImageView texv[16];
static VkSampler samp[4];

static void draws( VkCommandBuffer c, VkDescriptorPool pool, int from, int n )
{
    static const VkViewport vp = { 0, 0, 512, 512, 0, 1 }; static const VkRect2D sc = { { 0, 0 }, { 512, 512 } };
    int i, k;
    CmdSetViewport( c, 0, 1, &vp ); CmdSetScissor( c, 0, 1, &sc ); CmdBindIndexBuffer( c, ib, 0, VK_INDEX_TYPE_UINT16 );
    CmdSetPrimitiveTopology( c, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST ); CmdSetFrontFace( c, VK_FRONT_FACE_CLOCKWISE );
    CmdSetCullMode( c, 0 ); CmdSetDepthTestEnable( c, 1 ); CmdSetDepthWriteEnable( c, 1 ); CmdSetDepthCompareOp( c, VK_COMPARE_OP_LESS );
    for (i = from; i < from + n; i++)
    {
        VkDescriptorSet set[2]; uint32_t dyn = (i & 255) * 256; VkDeviceSize off[2] = { (i & 63) * 64, 0 }; VkBuffer vbs[2] = { vb, vb };
        VkDescriptorSetAllocateInfo a = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, 0, pool, 2, sl };
        float pc[16] = { i, i * 0.5f, 1, 2 };
        const int pushed = CmdPushDescriptorSetKHR && i % 8 == 7;

        if (i % 4 == 0) CmdBindPipeline( c, VK_PIPELINE_BIND_POINT_GRAPHICS, gpipe[(i / 4) & 7] );
        if (i % 16 == 0) { CmdSetCullMode( c, i / 16 % 3 ); CmdSetDepthCompareOp( c, i / 16 % 8 ); CmdSetStencilReference( c, 3, i & 255 ); CmdSetBlendConstants( c, pc ); }
        if (pushed)
        {
            VkDescriptorBufferInfo b = { ub, dyn, 256 }; VkDescriptorImageInfo im = { samp[i & 3], texv[i & 15], VK_IMAGE_LAYOUT_GENERAL };
            VkWriteDescriptorSet w[2] = { { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, 0, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 0, &b },
                                          { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, 0, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &im } };
            struct { VkDescriptorBufferInfo b; VkDescriptorImageInfo i; } d = { b, im };
            CmdBindPipeline( c, VK_PIPELINE_BIND_POINT_GRAPHICS, ppipe );
            if (i & 8) CmdPushDescriptorSetWithTemplateKHR( c, ptmpl, playout, 0, &d );
            else CmdPushDescriptorSetKHR( c, VK_PIPELINE_BIND_POINT_GRAPHICS, playout, 0, 2, w );
        }
        else
        {
            OK( AllocateDescriptorSets( dev, &a, set ) );
            if (i & 1)
            {
                tdata t; for (k = 0; k < 2; k++) t.ub[k] = (VkDescriptorBufferInfo){ ub, 0, 256 };
                for (k = 0; k < 4; k++) t.tex[k] = (VkDescriptorImageInfo){ samp[k], texv[(i + k) & 15], VK_IMAGE_LAYOUT_GENERAL };
                UpdateDescriptorSetWithTemplate( dev, set[0], tmpl, &t );
                UpdateDescriptorSetWithTemplate( dev, set[1], tmpl, &t );
            }
            else for (k = 0; k < 2; k++)
            {
                VkDescriptorBufferInfo b[2] = { { ub, 0, 256 }, { ub, 0, 256 } }; VkDescriptorImageInfo im[4]; int j;
                VkWriteDescriptorSet w[2] = { { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, set[k], 0, 0, 2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 0, b },
                                              { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, set[k], 1, 0, 4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, im } };
                for (j = 0; j < 4; j++) im[j] = (VkDescriptorImageInfo){ samp[j], texv[(i + j + k) & 15], VK_IMAGE_LAYOUT_GENERAL };
                UpdateDescriptorSets( dev, 2, w, 0, 0 );
            }
            { uint32_t dy[4] = { dyn, dyn, dyn, dyn }; CmdBindDescriptorSets( c, VK_PIPELINE_BIND_POINT_GRAPHICS, lay, 0, 2, set, 4, dy ); }
        }
        CmdBindVertexBuffers( c, 0, 2, vbs, off );
        CmdPushConstants( c, pushed ? playout : lay, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 64, pc );
        if (CmdDrawMultiIndexedEXT && i % 8 == 3)
        {
            VkMultiDrawIndexedInfoEXT m[6]; for (k = 0; k < 6; k++) m[k] = (VkMultiDrawIndexedInfoEXT){ k * 6, 6, k };
            CmdDrawMultiIndexedEXT( c, 6, m, 1, 0, sizeof(m[0]), 0 );
        }
        else if (i % 32 == 5) CmdDrawIndexedIndirect( c, qb, 0, 1, 20 );
        else if (i % 8 == 6) CmdDraw( c, 6, 1, 0, i );
        else CmdDrawIndexed( c, 6, 1, i & 31, 0, i );
        if (pushed) CmdBindPipeline( c, VK_PIPELINE_BIND_POINT_GRAPHICS, gpipe[i & 7] );
    }
}

int main( int argc, char **argv )
{
    int frames = argc > 2 ? atoi( argv[2] ) : 100, n = argc > 3 ? atoi( argv[3] ) : 1000, i, f;
    void *lib = dlopen( argv[1], RTLD_NOW );
    PFN_vkGetInstanceProcAddr gi = lib ? (PFN_vkGetInstanceProcAddr)dlsym( lib, "vk_icdGetInstanceProcAddr" ) : 0;
    VkInstance inst; VkPhysicalDevice pd; uint32_t cnt = 1; VkImage tex[16], color, depth, ms, res; VkImageView colorv, depthv, msv, resv;
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, 0, "vksets", 1, "vksets", 1, VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ic = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, 0, 0, &app };
    VkPhysicalDeviceMultiDrawFeaturesEXT fmd = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_FEATURES_EXT };
    VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &fmd };
    VkPhysicalDeviceVulkan12Features f12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13 };
    VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12 };
    static const char *const ext[] = { "VK_EXT_multi_draw", "VK_KHR_push_descriptor" };
    float prio = 1; VkDeviceQueueCreateInfo qc = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, 0, 1, &prio };
    VkDeviceCreateInfo dc = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2, 0, 1, &qc, 0, 0, 2, ext };
    VkRenderPass rp; VkFramebuffer fb; VkQueryPool qp; VkCommandPool cp; VkCommandBuffer cb, sec; VkDescriptorPool pool;

    if (!gi) { printf( "%s\n", dlerror() ); return 1; }
    OK( ((PFN_vkCreateInstance)gi( 0, "vkCreateInstance" ))( &ic, 0, &inst ) );
    ((PFN_vkEnumeratePhysicalDevices)gi( inst, "vkEnumeratePhysicalDevices" ))( inst, &cnt, &pd );
    if (!cnt) return 1;
    ((PFN_vkGetPhysicalDeviceFeatures2)gi( inst, "vkGetPhysicalDeviceFeatures2" ))( pd, &f2 );
    ((PFN_vkGetPhysicalDeviceMemoryProperties)gi( inst, "vkGetPhysicalDeviceMemoryProperties" ))( pd, &mp );
    f2.features.robustBufferAccess = 0;
    OK( ((PFN_vkCreateDevice)gi( inst, "vkCreateDevice" ))( pd, &dc, 0, &dev ) );
    { PFN_vkGetDeviceProcAddr gd = (PFN_vkGetDeviceProcAddr)gi( inst, "vkGetDeviceProcAddr" );
#define L(f) if (!(f = (PFN_vk##f)gd( dev, "vk" #f ))) { printf( "no vk" #f "\n" ); return 1; }
#define LO(f) f = (PFN_vk##f)gd( dev, "vk" #f );
      FUNCS( L ) OPTIONAL( LO ) }

    ub = buffer( 65536 + 256 ); vb = buffer( 1 << 16 ); ib = buffer( 4096 ); staging = buffer( 1 << 20 ); qb = buffer( 4096 );
    for (i = 0; i < 16; i++) tex[i] = image( VK_FORMAT_R8G8B8A8_UNORM, 64, 4, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &texv[i] );
    color = image( VK_FORMAT_R8G8B8A8_UNORM, 512, 1, 1, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &colorv );
    depth = image( VK_FORMAT_D32_SFLOAT, 512, 1, 1, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, &depthv );
    ms = image( VK_FORMAT_R8G8B8A8_UNORM, 256, 1, 4, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &msv );
    res = image( VK_FORMAT_R8G8B8A8_UNORM, 256, 1, 1, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &resv );
    for (i = 0; i < 4; i++) { VkSamplerCreateInfo s = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, 0, 0, i & 1, i >> 1 }; s.maxLod = 16; OK( CreateSampler( dev, &s, 0, &samp[i] ) ); }
    {
        const VkShaderStageFlags st = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutBinding b[2] = { { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2, st }, { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4, st } };
        VkDescriptorSetLayoutBinding p[2] = { { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, st }, { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, st } };
        VkDescriptorSetLayoutCreateInfo lc = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, 0, 0, 2, b };
        VkPushConstantRange r = { st, 0, 64 }; VkPipelineLayoutCreateInfo plc = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, 0, 0, 2, sl, 1, &r };
        VkDescriptorUpdateTemplateEntry e[2] = { { 0, 0, 2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 0, sizeof(VkDescriptorBufferInfo) },
                                                 { 1, 0, 4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * sizeof(VkDescriptorBufferInfo), sizeof(VkDescriptorImageInfo) } };
        VkDescriptorUpdateTemplateEntry pe[2] = { { 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 0, 0 },
                                                  { 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, sizeof(VkDescriptorBufferInfo), 0 } };
        VkDescriptorUpdateTemplateCreateInfo tc = { VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO, 0, 0, 2, e, VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET };
        VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 4 * n + 64 }, { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8 * n + 64 } };
        VkDescriptorPoolCreateInfo pc = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, 0, 0, 2 * n + 16, 2, ps };
        OK( CreateDescriptorSetLayout( dev, &lc, 0, &sl[0] ) ); sl[1] = sl[0];
        OK( CreatePipelineLayout( dev, &plc, 0, &lay ) );
        lc.pBindings = p; lc.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR; OK( CreateDescriptorSetLayout( dev, &lc, 0, &pl ) );
        plc.setLayoutCount = 1; plc.pSetLayouts = &pl; OK( CreatePipelineLayout( dev, &plc, 0, &playout ) );
        tc.descriptorSetLayout = sl[0]; OK( CreateDescriptorUpdateTemplate( dev, &tc, 0, &tmpl ) );
        tc.pDescriptorUpdateEntries = pe; tc.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS_KHR; tc.pipelineLayout = playout; tc.descriptorSetLayout = pl;
        OK( CreateDescriptorUpdateTemplate( dev, &tc, 0, &ptmpl ) );
        OK( CreateDescriptorPool( dev, &pc, 0, &pool ) );
    }
    {
        VkAttachmentDescription a[2] = { { 0, VK_FORMAT_R8G8B8A8_UNORM, 1, VK_ATTACHMENT_LOAD_OP_CLEAR, 0, 2, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL },
                                         { 0, VK_FORMAT_D32_SFLOAT, 1, VK_ATTACHMENT_LOAD_OP_CLEAR, 1, 2, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL } };
        VkAttachmentReference cr = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL }, dr = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
        VkSubpassDescription s[2] = { { 0, 0, 0, 0, 1, &cr, 0, &dr }, { 0, 0, 0, 0, 1, &cr, 0, &dr } };
        VkSubpassDependency d = { 0, 1, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT };
        VkRenderPassCreateInfo r = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, 0, 0, 2, a, 2, s, 1, &d }; VkImageView v[2] = { colorv, depthv };
        VkFramebufferCreateInfo fc = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, 0, 0, 0, 2, v, 512, 512, 1 };
        OK( CreateRenderPass( dev, &r, 0, &rp ) ); fc.renderPass = rp; OK( CreateFramebuffer( dev, &fc, 0, &fb ) );
    }
    {
        VkShaderModuleCreateInfo mv = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, sizeof(vksets_vert), vksets_vert }, mf = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, sizeof(vksets_frag), vksets_frag };
        VkShaderModule vs, fs; int32_t var; VkSpecializationMapEntry me = { 0, 0, 4 }; VkSpecializationInfo si = { 1, &me, 4, &var };
        VkPipelineShaderStageCreateInfo s[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_VERTEX_BIT, 0, "main" }, { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_FRAGMENT_BIT, 0, "main", &si } };
        VkVertexInputBindingDescription vbd[2] = { { 0, 32, 0 }, { 1, 16, 1 } }; VkVertexInputAttributeDescription va[3] = { { 0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0 }, { 1, 0, VK_FORMAT_R16G16_SFLOAT, 12 }, { 2, 1, VK_FORMAT_R8G8B8A8_UNORM, 0 } };
        VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, 0, 0, 2, vbd, 3, va };
        VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, 0, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
        VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, 0, 0, 1, 0, 1, 0 };
        VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO }; VkPipelineMultisampleStateCreateInfo mss = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, 0, 0, 1 };
        VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO }; VkPipelineColorBlendAttachmentState at = { 0, 6, 7, 0, 1, 0, 0, 15 };
        VkPipelineColorBlendStateCreateInfo bs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, 0, 0, 0, 0, 1, &at };
        VkDynamicState dy[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE,
            VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP };
        VkPipelineDynamicStateCreateInfo dys = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, 0, 0, sizeof(dy) / sizeof(dy[0]), dy };
        VkGraphicsPipelineCreateInfo g = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, 0, 0, 2, s, &vi, &ia, 0, &vp, &rs, &mss, &ds, &bs, &dys, lay, rp };
        OK( CreateShaderModule( dev, &mv, 0, &vs ) ); OK( CreateShaderModule( dev, &mf, 0, &fs ) ); s[0].module = vs; s[1].module = fs; rs.lineWidth = 1;
        for (i = 0; i < 8; i++) { var = i; at.blendEnable = i & 1; OK( CreateGraphicsPipelines( dev, 0, 1, &g, 0, &gpipe[i] ) ); }
        g.layout = playout; var = 100; OK( CreateGraphicsPipelines( dev, 0, 1, &g, 0, &ppipe ) );
    }
    { VkQueryPoolCreateInfo q = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, 0, 0, VK_QUERY_TYPE_OCCLUSION, 64 }; OK( CreateQueryPool( dev, &q, 0, &qp ) ); }
    { VkCommandPoolCreateInfo c = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO }; VkCommandBufferAllocateInfo a = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
      OK( CreateCommandPool( dev, &c, 0, &cp ) ); a.commandPool = cp; a.commandBufferCount = 1; OK( AllocateCommandBuffers( dev, &a, &cb ) );
      a.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY; OK( AllocateCommandBuffers( dev, &a, &sec ) ); }

    if (argc > 4 && atoi( argv[4] )) { printf( "BEGIN\n" ); fflush( stdout ); usleep( 300000 ); }
    for (f = 0; f < frames; f++)
    {
        VkCommandBufferInheritanceInfo ih = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO, 0, rp, 1, fb };
        VkCommandBufferBeginInfo b = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, 0, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        VkClearValue cv[2] = { { .color = { { 0, 0, 1, 1 } } }, { .depthStencil = { 1, 0 } } };
        VkRenderPassBeginInfo rb = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, 0, rp, fb, { { 0, 0 }, { 512, 512 } }, 2, cv };
        VkImageSubresourceLayers sl0 = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };

        ResetDescriptorPool( dev, pool, 0 ); ResetCommandPool( dev, cp, 0 ); OK( BeginCommandBuffer( cb, &b ) );
        CmdResetQueryPool( cb, qp, 0, 64 );
        for (i = 0; i < 16; i++)
        {
            VkImageMemoryBarrier ba = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, 0, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, ~0u, ~0u, tex[i], { VK_IMAGE_ASPECT_COLOR_BIT, 0, 4, 0, 1 } };
            VkBufferImageCopy bc = { 4096 * i, 0, 0, sl0, { 0, 0, 0 }, { 32, 32, 1 } }; VkBufferCopy cc = { 256 * i, 256 * i, 256 }; char d[256] = { i };
            CmdPipelineBarrier( cb, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, 1, &ba );
            if (i < 4) CmdCopyBufferToImage( cb, staging, tex[i], VK_IMAGE_LAYOUT_GENERAL, 1, &bc );
            CmdCopyBuffer( cb, staging, ub, 1, &cc ); CmdUpdateBuffer( cb, ub, 256 * i, 256, d );
            ba.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; ba.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            CmdPipelineBarrier( cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, 0, 0, 0, 1, &ba );
        }
        b.flags = VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT | VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; b.pInheritanceInfo = &ih;
        OK( BeginCommandBuffer( sec, &b ) ); draws( sec, pool, 0, n / 4 ); OK( EndCommandBuffer( sec ) );
        CmdBeginRenderPass( cb, &rb, VK_SUBPASS_CONTENTS_INLINE );
        CmdBeginQuery( cb, qp, f & 63, 0 ); draws( cb, pool, 0, n - n / 4 ); CmdEndQuery( cb, qp, f & 63 );
        { VkClearAttachment ca = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, { .depthStencil = { 1, 0 } } }; VkClearRect cr = { { { 0, 0 }, { 512, 512 } }, 0, 1 }; CmdClearAttachments( cb, 1, &ca, 1, &cr ); }
        CmdNextSubpass( cb, VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS ); CmdExecuteCommands( cb, 1, &sec );
        CmdEndRenderPass( cb );
        CmdCopyQueryPoolResults( cb, qp, 0, 16, qb, 0, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT );
        { VkImageCopy ic2 = { sl0, { 0, 0, 0 }, sl0, { 0, 0, 0 }, { 64, 64, 1 } }; VkImageBlit bl = { sl0, { { 0, 0, 0 }, { 512, 512, 1 } }, sl0, { { 0, 0, 0 }, { 64, 64, 1 } } }; VkImageResolve rv = { sl0, { 0, 0, 0 }, sl0, { 0, 0, 0 }, { 256, 256, 1 } }; VkBufferImageCopy bc = { 0, 0, 0, sl0, { 0, 0, 0 }, { 64, 64, 1 } };
          CmdCopyImage( cb, color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, tex[5], VK_IMAGE_LAYOUT_GENERAL, 1, &ic2 );
          CmdBlitImage( cb, color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, tex[6], VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_LINEAR );
          CmdResolveImage( cb, ms, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, res, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rv );
          CmdCopyImageToBuffer( cb, color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging, 1, &bc ); }
        CmdFillBuffer( cb, qb, 0, 256, 0 );
        OK( EndCommandBuffer( cb ) );
    }
    if (argc > 4 && atoi( argv[4] )) { printf( "END\n" ); fflush( stdout ); usleep( 300000 ); }
    printf( "vksets: %d frames of %d draws recorded\n", frames, n );
    return 0;
}
