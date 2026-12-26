// A Vulkan layer for profile-mesa.sh: TLNULL=1 leaves draws and dispatches out, as there is no GPU (not while $L/real
// exists), RADVNOOP lets a program show frames without a screen; each frame is a line in $L/tl.log
#include "vulkan/vulkan.h"
#include "vulkan/vk_layer.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <sys/mman.h>
#include <errno.h>
#include <mutex>
#include <vector>
#include <algorithm>
#include <unistd.h>
#include <time.h>
using namespace std;
static PFN_vkGetInstanceProcAddr gip; static PFN_vkGetDeviceProcAddr gdp; static VkInstance INST; static VkDevice DEV;
static FILE*F; static mutex M; static bool nul,noop; static atomic<bool> real{false}; static char rp[512];
static atomic<unsigned> nd,nc,np; static atomic<uint64_t> pus,upb,mem; static unsigned fr;
static double now(){timespec t;clock_gettime(CLOCK_REALTIME,&t);return t.tv_sec+t.tv_nsec/1e9;}
static void init(){ if(F)return; lock_guard<mutex> g(M); if(F)return; const char*l=getenv("L"); char p[512]; snprintf(p,512,"%s/tl.log",l?l:"/tmp"); snprintf(rp,512,"%s/real",l?l:"/tmp"); noop=getenv("RADVNOOP")!=0; const char*n=getenv("TLNULL"); nul=n&&*n=='1'; F=fopen(p,"a"); setvbuf(F,0,_IOLBF,4096);}
#define N(f) ((PFN_vk##f)gdp(DEV,"vk" #f))
#define NX(f) static PFN_vk##f nx=0; if(!nx)nx=N(f)
#define API(r) VKAPI_ATTR r VKAPI_CALL
API(VkResult) p_CreateInstance(const VkInstanceCreateInfo*c,const VkAllocationCallbacks*a,VkInstance*o){init();
 auto l=(VkLayerInstanceCreateInfo*)c->pNext; while(l&&!(l->sType==VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO&&l->function==VK_LAYER_LINK_INFO))l=(VkLayerInstanceCreateInfo*)l->pNext;
 auto g=l->u.pLayerInfo->pfnNextGetInstanceProcAddr; l->u.pLayerInfo=l->u.pLayerInfo->pNext; VkInstanceCreateInfo ci=*c; vector<const char*> ex(c->ppEnabledExtensionNames,c->ppEnabledExtensionNames+c->enabledExtensionCount); if(noop){bool h=false;for(auto e:ex)h|=!strcmp(e,"VK_EXT_headless_surface"); if(!h)ex.push_back("VK_EXT_headless_surface"); ci.enabledExtensionCount=ex.size(); ci.ppEnabledExtensionNames=ex.data();}
 auto r=((PFN_vkCreateInstance)g(0,"vkCreateInstance"))(&ci,a,o); if(!r){gip=g;INST=*o;fprintf(F,"INSTANCE %.3f\n",now());} return r;}
API(VkResult) p_CreateDevice(VkPhysicalDevice pd,const VkDeviceCreateInfo*c,const VkAllocationCallbacks*a,VkDevice*o){
 auto l=(VkLayerDeviceCreateInfo*)c->pNext; while(l&&!(l->sType==VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO&&l->function==VK_LAYER_LINK_INFO))l=(VkLayerDeviceCreateInfo*)l->pNext;
 auto gi=l->u.pLayerInfo->pfnNextGetInstanceProcAddr; auto gd=l->u.pLayerInfo->pfnNextGetDeviceProcAddr; l->u.pLayerInfo=l->u.pLayerInfo->pNext;
 auto r=((PFN_vkCreateDevice)gi(INST,"vkCreateDevice"))(pd,c,a,o); if(!r){gdp=gd;DEV=*o;fprintf(F,"DEVICE %.3f\n",now());} return r;}
API(VkResult) p_CreateComputePipelines(VkDevice d,VkPipelineCache pc,uint32_t n,const VkComputePipelineCreateInfo*c,const VkAllocationCallbacks*a,VkPipeline*o){NX(CreateComputePipelines);double t=now();auto r=nx(d,pc,n,c,a,o);pus+=(now()-t)*1e6;np+=n;return r;}
API(VkResult) p_CreateGraphicsPipelines(VkDevice d,VkPipelineCache pc,uint32_t n,const VkGraphicsPipelineCreateInfo*c,const VkAllocationCallbacks*a,VkPipeline*o){NX(CreateGraphicsPipelines);double t=now();auto r=nx(d,pc,n,c,a,o);pus+=(now()-t)*1e6;np+=n;return r;}
API(VkResult) p_AllocateMemory(VkDevice d,const VkMemoryAllocateInfo*i,const VkAllocationCallbacks*a,VkDeviceMemory*o){NX(AllocateMemory);auto r=nx(d,i,a,o);if(getenv("TLALLOC"))fprintf(F,"ALLOC %.3f %llu t%u r%d\n",now(),(unsigned long long)i->allocationSize,i->memoryTypeIndex,r);if(!r)mem+=i->allocationSize;else fprintf(F,"ALLOCFAIL %.3f size %llu type %u r %d total %llu\n",now(),(unsigned long long)i->allocationSize,i->memoryTypeIndex,r,(unsigned long long)(mem>>20));return r;}
API(VkResult) p_CreateSwapchainKHR(VkDevice d,const VkSwapchainCreateInfoKHR*c,const VkAllocationCallbacks*a,VkSwapchainKHR*o){NX(CreateSwapchainKHR);fprintf(F,"SWAPCHAIN %.3f %ux%u mode %d\n",now(),c->imageExtent.width,c->imageExtent.height,c->presentMode);return nx(d,c,a,o);}
#define GO(x) x++; if(nul&&!real)return;
API(void) p_CmdDispatch(VkCommandBuffer c,uint32_t x,uint32_t y,uint32_t z){NX(CmdDispatch);GO(nc)nx(c,x,y,z);}
API(void) p_CmdDispatchIndirect(VkCommandBuffer c,VkBuffer b,VkDeviceSize o){NX(CmdDispatchIndirect);GO(nc)nx(c,b,o);}
API(void) p_CmdDraw(VkCommandBuffer c,uint32_t v,uint32_t i,uint32_t f,uint32_t g){NX(CmdDraw);GO(nd)nx(c,v,i,f,g);}
API(void) p_CmdDrawIndexed(VkCommandBuffer c,uint32_t v,uint32_t i,uint32_t f,int32_t o,uint32_t g){NX(CmdDrawIndexed);GO(nd)nx(c,v,i,f,o,g);}
API(void) p_CmdDrawIndirect(VkCommandBuffer c,VkBuffer b,VkDeviceSize o,uint32_t n,uint32_t s){NX(CmdDrawIndirect);GO(nd)nx(c,b,o,n,s);}
API(void) p_CmdDrawIndexedIndirect(VkCommandBuffer c,VkBuffer b,VkDeviceSize o,uint32_t n,uint32_t s){NX(CmdDrawIndexedIndirect);GO(nd)nx(c,b,o,n,s);}
API(void) p_CmdDrawMultiEXT(VkCommandBuffer c,uint32_t n,const VkMultiDrawInfoEXT*p,uint32_t i,uint32_t f,uint32_t s){NX(CmdDrawMultiEXT);GO(nd)nx(c,n,p,i,f,s);}
API(void) p_CmdDrawMultiIndexedEXT(VkCommandBuffer c,uint32_t n,const VkMultiDrawIndexedInfoEXT*p,uint32_t i,uint32_t f,uint32_t s,const int32_t*o){NX(CmdDrawMultiIndexedEXT);GO(nd)nx(c,n,p,i,f,s,o);}
API(void) p_CmdCopyBufferToImage2(VkCommandBuffer c,const VkCopyBufferToImageInfo2*i){NX(CmdCopyBufferToImage2);for(uint32_t k=0;k<i->regionCount;k++){auto&e=i->pRegions[k].imageExtent;upb+=(uint64_t)e.width*e.height*e.depth;}nx(c,i);}
static atomic<uint64_t> rar; static atomic<unsigned> szs[4];
API(void) p_CmdBeginRendering(VkCommandBuffer c,const VkRenderingInfo*i){NX(CmdBeginRendering);uint32_t w=i->renderArea.extent.width,h=i->renderArea.extent.height;rar+=(uint64_t)w*h;if(w==1920&&h==1080)szs[0]++;else if(w==1440)szs[1]++;else if(w==1280&&h==720)szs[2]++;else if(w==960)szs[3]++;nx(c,i);}
API(VkResult) p_QueuePresentKHR(VkQueue Q,const VkPresentInfoKHR*i){NX(QueuePresentKHR);auto r=nx(Q,i);fr++;
 fprintf(F,"P %.3f %u d%u c%u p%u pus%llu up%llu mem%llu%s\n",now(),fr,nd.exchange(0),nc.exchange(0),np.exchange(0),(unsigned long long)pus.exchange(0),(unsigned long long)upb.exchange(0),(unsigned long long)(mem>>20),real?" R":""); if(nul)real=!access(rp,F_OK); return r;}
// ---- RADVNOOP=1: the host RADV on the no-op kernel shim: nothing runs on a GPU, so queries and events answer at once and the swapchain is made here
#include <unordered_map>
struct SC{vector<VkImage> im;vector<VkDeviceMemory> mm;uint32_t k=0;}; static unordered_map<uint64_t,SC> scs; static VkQueue Q0; static uint64_t scid=0x5c0000;
API(VkResult) n_CreateXlibSurfaceKHR(VkInstance i,const void*c,const VkAllocationCallbacks*a,VkSurfaceKHR*o){VkHeadlessSurfaceCreateInfoEXT h={VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};return ((PFN_vkCreateHeadlessSurfaceEXT)gip(INST,"vkCreateHeadlessSurfaceEXT"))(i,&h,a,o);}
API(VkBool32) n_GetPhysicalDeviceXlibPresentationSupportKHR(VkPhysicalDevice,uint32_t q,void*,unsigned long){return q==0;}
API(VkResult) n_GetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice,uint32_t q,VkSurfaceKHR,VkBool32*o){*o=q==0;return VK_SUCCESS;}
API(VkResult) n_CreateSwapchainKHR(VkDevice d,const VkSwapchainCreateInfoKHR*c,const VkAllocationCallbacks*a,VkSwapchainKHR*o){
 fprintf(F,"SWAPCHAIN %.3f %ux%u mode %d\n",now(),c->imageExtent.width,c->imageExtent.height,c->presentMode); SC s; VkPhysicalDeviceMemoryProperties mp; 
 for(uint32_t k=0;k<max(3u,c->minImageCount);k++){VkImageCreateInfo i={VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; VkImageFormatListCreateInfo fl={VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO}; for(auto p=(const VkBaseInStructure*)c->pNext;p;p=p->pNext)if(p->sType==fl.sType){fl=*(const VkImageFormatListCreateInfo*)p;fl.pNext=0;i.pNext=&fl;}
  if(c->flags&VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR)i.flags|=VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT|VK_IMAGE_CREATE_EXTENDED_USAGE_BIT; i.imageType=VK_IMAGE_TYPE_2D;i.format=c->imageFormat;i.extent={c->imageExtent.width,c->imageExtent.height,1};i.mipLevels=1;i.arrayLayers=c->imageArrayLayers;i.samples=VK_SAMPLE_COUNT_1_BIT;i.usage=c->imageUsage; VkImage im; if(auto r=N(CreateImage)(d,&i,a,&im))return r;
  VkMemoryRequirements q; N(GetImageMemoryRequirements)(d,im,&q); VkMemoryAllocateInfo m={VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; m.allocationSize=q.size; m.memoryTypeIndex=__builtin_ctz(q.memoryTypeBits); VkDeviceMemory mm; if(auto r=N(AllocateMemory)(d,&m,a,&mm))return r; N(BindImageMemory)(d,im,mm,0); s.im.push_back(im);s.mm.push_back(mm);}
 lock_guard<mutex> g(M); scs[++scid]=s; *o=(VkSwapchainKHR)scid; return VK_SUCCESS;}
API(void) n_DestroySwapchainKHR(VkDevice,VkSwapchainKHR s,const VkAllocationCallbacks*){lock_guard<mutex> g(M);scs.erase((uint64_t)s);}
API(VkResult) n_GetSwapchainImagesKHR(VkDevice,VkSwapchainKHR s,uint32_t*n,VkImage*p){lock_guard<mutex> g(M);auto&v=scs[(uint64_t)s].im;if(p){*n=min<uint32_t>(*n,v.size());copy(v.begin(),v.begin()+*n,p);}else *n=v.size();return VK_SUCCESS;}
API(void) n_GetDeviceQueue(VkDevice d,uint32_t f,uint32_t i,VkQueue*q){NX(GetDeviceQueue);nx(d,f,i,q);if(!f)Q0=*q;}
static VkResult sig(VkSemaphore s,VkFence f){VkSubmitInfo i={VK_STRUCTURE_TYPE_SUBMIT_INFO};if(s){i.signalSemaphoreCount=1;i.pSignalSemaphores=&s;}return N(QueueSubmit)(Q0,1,&i,f);}
API(VkResult) n_AcquireNextImageKHR(VkDevice,VkSwapchainKHR s,uint64_t,VkSemaphore e,VkFence f,uint32_t*i){{lock_guard<mutex> g(M);auto&c=scs[(uint64_t)s];*i=c.k++%c.im.size();}return sig(e,f);}
API(VkResult) n_AcquireNextImage2KHR(VkDevice d,const VkAcquireNextImageInfoKHR*a,uint32_t*i){return n_AcquireNextImageKHR(d,a->swapchain,0,a->semaphore,a->fence,i);}
API(VkResult) n_QueuePresentKHR(VkQueue Q,const VkPresentInfoKHR*i){vector<VkPipelineStageFlags> st(i->waitSemaphoreCount,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);VkSubmitInfo u={VK_STRUCTURE_TYPE_SUBMIT_INFO};u.waitSemaphoreCount=i->waitSemaphoreCount;u.pWaitSemaphores=i->pWaitSemaphores;u.pWaitDstStageMask=st.data();auto r=N(QueueSubmit)(Q,1,&u,0);if(i->pResults)for(uint32_t k=0;k<i->swapchainCount;k++)i->pResults[k]=r;fr++;
 fprintf(F,"P %.3f %u d%u c%u p%u pus%llu up%llu mem%llu ra%.2f 1080:%u 1440:%u 1280:%u 960:%u\n",now(),fr,nd.exchange(0),nc.exchange(0),np.exchange(0),(unsigned long long)pus.exchange(0),(unsigned long long)upb.exchange(0),(unsigned long long)(mem>>20),rar.exchange(0)/1e6,szs[0].exchange(0),szs[1].exchange(0),szs[2].exchange(0),szs[3].exchange(0));return r;}
static unordered_map<uint64_t,uint64_t> tv; static mutex T;
static void tset(VkSemaphore s,uint64_t v){lock_guard<mutex> g(T);auto&x=tv[(uint64_t)s];x=max(x,v);}
API(VkResult) n_CreateSemaphore(VkDevice d,const VkSemaphoreCreateInfo*c,const VkAllocationCallbacks*a,VkSemaphore*o){NX(CreateSemaphore);auto r=nx(d,c,a,o);if(!r)for(auto p=(const VkBaseInStructure*)c->pNext;p;p=p->pNext)if(p->sType==VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO){auto t=(const VkSemaphoreTypeCreateInfo*)p;if(t->semaphoreType==VK_SEMAPHORE_TYPE_TIMELINE){lock_guard<mutex> g(T);tv[(uint64_t)*o]=t->initialValue;}}return r;}
API(VkResult) n_QueueSubmit2(VkQueue Q,uint32_t n,const VkSubmitInfo2*s,VkFence f){NX(QueueSubmit2);vector<VkSubmitInfo2> v(s,s+n);vector<vector<VkSemaphoreSubmitInfo>> k(2*n);vector<pair<VkSemaphore,uint64_t>> done;
 for(uint32_t i=0;i<n;i++){for(int w=0;w<2;w++){auto*p=w?s[i].pSignalSemaphoreInfos:s[i].pWaitSemaphoreInfos;uint32_t c=w?s[i].signalSemaphoreInfoCount:s[i].waitSemaphoreInfoCount;auto&o=k[2*i+w];for(uint32_t j=0;j<c;j++){bool tl;{lock_guard<mutex> g(T);tl=tv.count((uint64_t)p[j].semaphore);}if(!tl)o.push_back(p[j]);else if(w)done.push_back({p[j].semaphore,p[j].value});}}
  v[i].waitSemaphoreInfoCount=k[2*i].size();v[i].pWaitSemaphoreInfos=k[2*i].data();v[i].signalSemaphoreInfoCount=k[2*i+1].size();v[i].pSignalSemaphoreInfos=k[2*i+1].data();}
 auto r=nx(Q,n,v.data(),f);for(auto&d:done)tset(d.first,d.second);return r;}
API(VkResult) n_SignalSemaphore(VkDevice,const VkSemaphoreSignalInfo*i){tset(i->semaphore,i->value);return VK_SUCCESS;}
API(VkResult) n_GetSemaphoreCounterValue(VkDevice,VkSemaphore s,uint64_t*o){lock_guard<mutex> g(T);*o=tv[(uint64_t)s];return VK_SUCCESS;}
API(VkResult) n_WaitSemaphores(VkDevice,const VkSemaphoreWaitInfo*i,uint64_t to){double e=now()+min(1e4,to/1e9);while(1){uint32_t ok=0;{lock_guard<mutex> g(T);for(uint32_t k=0;k<i->semaphoreCount;k++)ok+=tv[(uint64_t)i->pSemaphores[k]]>=i->pValues[k];}if(ok==i->semaphoreCount||((i->flags&VK_SEMAPHORE_WAIT_ANY_BIT)&&ok))return VK_SUCCESS;if(now()>e)return VK_TIMEOUT;usleep(200);}}
API(VkResult) n_MapMemory2KHR(VkDevice d,const void*i,void**p){typedef VkResult(VKAPI_PTR*F2)(VkDevice,const void*,void**);static F2 nx=0;if(!nx)nx=(F2)gdp(DEV,"vkMapMemory2KHR");auto r=nx(d,i,p);if(getenv("TLALLOC")||r)fprintf(F,"MAP2 %.3f r%d errno %d\n",now(),r,errno);return r;}
API(VkResult) n_MapMemory(VkDevice d,VkDeviceMemory m,VkDeviceSize o,VkDeviceSize z,VkMemoryMapFlags f,void**p){NX(MapMemory);auto r=nx(d,m,o,z,f,p);if(getenv("TLALLOC")||r)fprintf(F,"MAP %.3f r%d errno %d\n",now(),r,errno);return r;}
API(VkResult) n_CreateBuffer(VkDevice d,const VkBufferCreateInfo*c,const VkAllocationCallbacks*a,VkBuffer*o){NX(CreateBuffer);auto r=nx(d,c,a,o);if(r)fprintf(F,"BUF %.3f size %llu r%d\n",now(),(unsigned long long)c->size,r);return r;}
API(VkResult) n_GetMemoryFdKHR(VkDevice,const void*,int*o){*o=memfd_create("shared",1);return *o<0?VK_ERROR_TOO_MANY_OBJECTS:VK_SUCCESS;}
API(VkResult) n_WaitForPresentKHR(VkDevice,VkSwapchainKHR,uint64_t,uint64_t){return VK_SUCCESS;}
API(VkResult) n_WaitForPresent2KHR(VkDevice,VkSwapchainKHR,const void*){return VK_SUCCESS;}
API(VkResult) n_ReleaseSwapchainImagesKHR(VkDevice,const void*){return VK_SUCCESS;}
API(VkResult) n_GetEventStatus(VkDevice,VkEvent){return VK_EVENT_SET;}
API(VkResult) n_GetQueryPoolResults(VkDevice,VkQueryPool,uint32_t,uint32_t n,size_t z,void*p,VkDeviceSize st,VkQueryResultFlags f){memset(p,0,z);if(f&(VK_QUERY_RESULT_WITH_AVAILABILITY_BIT)){size_t w=(f&VK_QUERY_RESULT_64_BIT)?8:4;size_t one=st?st:z/max(1u,n);for(uint32_t k=0;k<n&&(k+1)*one<=z;k++)((char*)p)[k*one+(n>1&&st?0:one-w)]=1;}return VK_SUCCESS;}
static PFN_vkVoidFunction mine(const char*n){
#define Z(f) if(!strcmp(n,"vk" #f))return (PFN_vkVoidFunction)n_##f;
 if(noop){Z(CreateXlibSurfaceKHR)Z(GetPhysicalDeviceXlibPresentationSupportKHR)Z(GetPhysicalDeviceSurfaceSupportKHR)Z(CreateSwapchainKHR)Z(DestroySwapchainKHR)Z(GetSwapchainImagesKHR)Z(GetDeviceQueue)Z(AcquireNextImageKHR)Z(AcquireNextImage2KHR)Z(QueuePresentKHR)Z(GetEventStatus)Z(WaitForPresentKHR)Z(WaitForPresent2KHR)Z(ReleaseSwapchainImagesKHR)if(!strcmp(n,"vkReleaseSwapchainImagesEXT"))return (PFN_vkVoidFunction)n_ReleaseSwapchainImagesKHR;Z(GetMemoryFdKHR)Z(MapMemory2KHR)Z(MapMemory)Z(CreateBuffer)Z(CreateSemaphore)Z(QueueSubmit2)Z(SignalSemaphore)Z(GetSemaphoreCounterValue)Z(WaitSemaphores)if(!strcmp(n,"vkQueueSubmit2KHR"))return (PFN_vkVoidFunction)n_QueueSubmit2;Z(GetQueryPoolResults)}
#define E(f) if(!strcmp(n,"vk" #f))return (PFN_vkVoidFunction)p_##f;
 E(CreateInstance)E(CreateDevice)E(CreateComputePipelines)E(CreateGraphicsPipelines)E(AllocateMemory)E(CreateSwapchainKHR)E(CmdDispatch)E(CmdDispatchIndirect)E(CmdDraw)E(CmdDrawIndexed)E(CmdDrawIndirect)E(CmdDrawIndexedIndirect)E(CmdDrawMultiEXT)E(CmdDrawMultiIndexedEXT)E(CmdCopyBufferToImage2)E(QueuePresentKHR)E(CmdBeginRendering)if(!strcmp(n,"vkCmdBeginRenderingKHR"))return (PFN_vkVoidFunction)p_CmdBeginRendering;
 if(!strcmp(n,"vkCmdCopyBufferToImage2KHR"))return (PFN_vkVoidFunction)p_CmdCopyBufferToImage2; return 0;}
extern "C" __attribute__((visibility("default"))) VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL gs_GetDeviceProcAddr(VkDevice d,const char*n){if(!strcmp(n,"vkGetDeviceProcAddr"))return (PFN_vkVoidFunction)gs_GetDeviceProcAddr;auto r=gdp(d,n);auto m=mine(n);return m&&(r||!strcmp(n,"vkCreateDevice"))?m:r;}
extern "C" __attribute__((visibility("default"))) VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL gs_GetInstanceProcAddr(VkInstance i,const char*n){if(!strcmp(n,"vkGetInstanceProcAddr"))return (PFN_vkVoidFunction)gs_GetInstanceProcAddr;if(!strcmp(n,"vkGetDeviceProcAddr"))return (PFN_vkVoidFunction)gs_GetDeviceProcAddr;auto m=mine(n);if(m)return m;return gip?gip(i,n):0;}
