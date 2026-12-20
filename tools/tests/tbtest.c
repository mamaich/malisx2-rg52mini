/*
 * tbtest: do fragment shaders fetch texel buffers right? Texel buffers of
 * 1024 random texels (R32G32B32A32_SFLOAT, R32G32_SFLOAT, R8G8B8A8_UNORM,
 * R16G16_SFLOAT, R32_UINT, R8G8B8A8_SINT, B8G8R8A8_UNORM, a storage texel
 * buffer read by imageLoad, an array of 20 of which one is chosen by a push
 * constant and one by the constant index 17; R8_UINT, R16_UINT,
 * R8G8B8A8_UINT and R32G32_UINT, the formats of Dolphin's palettes and
 * texture decoding, and a palette lookup through two of them) are read by
 * texelFetch in the
 * fragment shader of a 64x17 R32G32B32A32_UINT target: pixel (x, y) reads
 * texel y * 64 + x and writes its bits, one pipeline per case (tb.frag,
 * specialization constant CASE). Texels 0-1023 must match the CPU's
 * conversion (UNORM within 2 ulp); texels 1024-1087 lie past the end, and
 * for them the test only prints a hash and the first value, to compare
 * between drivers or compiler settings (robustBufferAccess allows several
 * answers). Exit status 0 when every texel in bounds matched.
 *
 * Mesa's Bifrost compiler fetches a texel buffer in a fragment shader with
 * one LD_ATTR since 20.12.2026 (LEA_ATTR + LD_CVT with
 * BIFROST_MESA_DEBUG=nobufattr): run it both ways and compare the output.
 *
 * The array case indexes by a push constant, which needs
 * shaderUniformTexelBufferArrayDynamicIndexing; the test does not enable it.
 * malisx2 compiles it all the same; libmali (g29p1) refuses the shader
 * module's pipelines (VK_ERROR_INITIALIZATION_FAILED).
 *
 * Build (on the PC): clang-19 --target=aarch64-linux-gnu --sysroot=<sysroot>
 *   -I<mesa>/include -O2 tbtest.c -o tbtest -l:libvulkan.so.1 -lm --ld-path=/usr/bin/ld.lld-19
 * Shaders (on the console): glslangValidator -V tb.vert -o tb.vert.spv, the same for tb.frag.
 * Run: DARKOS_VULKAN=<driver .so> ./tbtest <dir with tb.vert.spv, tb.frag.spv>
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define W 64
#define H 17
#define N 1024 /* texels in each buffer; pixels W * H = 1088 */
#define NARR 20
#define NCASES 16
#define NBIND 13 /* bindings of the set; binding 8 is the array */

#define CHECK(x)                                                                       \
   do {                                                                                \
      VkResult r_ = (x);                                                               \
      if (r_ != VK_SUCCESS) {                                                          \
         fprintf(stderr, "%s:%d: %s = %d\n", __FILE__, __LINE__, #x, r_);              \
         exit(2);                                                                      \
      }                                                                                \
   } while (0)

static VkDevice dev;
static VkPhysicalDevice pd;
static VkPhysicalDeviceMemoryProperties mp;

static uint32_t
mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
      if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want)
         return i;
   fprintf(stderr, "no memory type for 0x%x\n", want);
   exit(2);
}

struct buf {
   VkBuffer b;
   VkDeviceMemory m;
   void *map;
};

static struct buf
make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, const void *data)
{
   struct buf r;
   VkBufferCreateInfo bi = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage,
   };
   CHECK(vkCreateBuffer(dev, &bi, NULL, &r.b));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(dev, r.b, &req);
   VkMemoryAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
      .memoryTypeIndex = mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
   };
   CHECK(vkAllocateMemory(dev, &ai, NULL, &r.m));
   CHECK(vkBindBufferMemory(dev, r.b, r.m, 0));
   CHECK(vkMapMemory(dev, r.m, 0, VK_WHOLE_SIZE, 0, &r.map));
   if (data)
      memcpy(r.map, data, size);
   else
      memset(r.map, 0, size);
   return r;
}

static VkShaderModule
load_spv(const char *dir, const char *name)
{
   char path[512];
   snprintf(path, sizeof(path), "%s/%s", dir, name);
   FILE *f = fopen(path, "rb");
   if (!f) {
      perror(path);
      exit(2);
   }
   fseek(f, 0, SEEK_END);
   long n = ftell(f);
   fseek(f, 0, SEEK_SET);
   uint32_t *code = malloc(n);
   if (fread(code, 1, n, f) != (size_t)n) {
      perror(path);
      exit(2);
   }
   fclose(f);
   VkShaderModuleCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = n, .pCode = code,
   };
   VkShaderModule m;
   CHECK(vkCreateShaderModule(dev, &ci, NULL, &m));
   free(code);
   return m;
}

static uint32_t rng = 12345;
static uint32_t
rnd(void)
{
   rng ^= rng << 13;
   rng ^= rng >> 17;
   rng ^= rng << 5;
   return rng;
}

static float
rnd_float(void)
{
   return (float)((int)(rnd() % 2000001) - 1000000) / 1024.0f;
}

static uint32_t
fbits(float f)
{
   uint32_t u;
   memcpy(&u, &f, 4);
   return u;
}

static float
half_to_float(uint16_t h)
{
   const int e = (h >> 10) & 31, m = h & 1023;
   float v = e ? ldexpf(1024 + m, e - 25) : ldexpf(m, -24);
   return (h & 0x8000) ? -v : v;
}

static bool
supported(VkFormat f, VkFormatFeatureFlags want)
{
   VkFormatProperties fp;
   vkGetPhysicalDeviceFormatProperties(pd, f, &fp);
   return (fp.bufferFeatures & want) == want;
}

/* One texel buffer: its data, format and view. */
struct tbuf {
   struct buf b;
   VkBufferView v;
};

static struct tbuf
make_tbuf(const void *data, VkDeviceSize size, VkFormat fmt)
{
   struct tbuf t;
   t.b = make_buffer(size, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT |
                              VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT, data);
   VkBufferViewCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, .buffer = t.b.b, .format = fmt,
      .offset = 0, .range = VK_WHOLE_SIZE,
   };
   CHECK(vkCreateBufferView(dev, &ci, NULL, &t.v));
   return t;
}

/* The data of every case */
static float f4[N][4], f2[N][2], img[N][4], arr[NARR][N][4];
static uint8_t u8[N][4], bgra[N][4];
static int8_t s8[N][4];
static uint16_t h2[N][2];
static uint32_t u32[N], rg32[N][2];
static uint8_t r8[N];
static uint16_t r16[N];

static const char *case_name[NCASES] = {
   "R32G32B32A32_SFLOAT", "R32G32_SFLOAT", "R8G8B8A8_UNORM", "R16G16_SFLOAT",
   "R32_UINT", "R8G8B8A8_SINT", "B8G8R8A8_UNORM", "storage R32G32B32A32_SFLOAT",
   "array[push constant 5]", "array[17]", "two fetches, .yx and .x",
   "R8_UINT", "R16_UINT", "R8G8B8A8_UINT", "R32G32_UINT", "palette lookup R8 -> R16, RGBA8",
};

/* What pixel i of a case must hold; tol: how many ulp a component may be off. */
static void
expect(int c, int i, uint32_t w[4], int *tol)
{
   *tol = 0;
   switch (c) {
   case 0:
      for (int k = 0; k < 4; k++)
         w[k] = fbits(f4[i][k]);
      break;
   case 1:
      w[0] = fbits(f2[i][0]), w[1] = fbits(f2[i][1]), w[2] = 0, w[3] = fbits(1.0f);
      break;
   case 2:
      for (int k = 0; k < 4; k++)
         w[k] = fbits(u8[i][k] / 255.0f);
      *tol = 2;
      break;
   case 3:
      w[0] = fbits(half_to_float(h2[i][0])), w[1] = fbits(half_to_float(h2[i][1]));
      w[2] = 0, w[3] = fbits(1.0f);
      break;
   case 4:
      w[0] = u32[i], w[1] = 0, w[2] = 0, w[3] = 1;
      break;
   case 5:
      for (int k = 0; k < 4; k++)
         w[k] = (uint32_t)(int32_t)s8[i][k];
      break;
   case 6: /* memory B, G, R, A */
      w[0] = fbits(bgra[i][2] / 255.0f), w[1] = fbits(bgra[i][1] / 255.0f);
      w[2] = fbits(bgra[i][0] / 255.0f), w[3] = fbits(bgra[i][3] / 255.0f);
      *tol = 2;
      break;
   case 7:
      for (int k = 0; k < 4; k++)
         w[k] = fbits(img[i][k]);
      break;
   case 8:
      for (int k = 0; k < 4; k++)
         w[k] = fbits(arr[5][i][k]);
      break;
   case 9:
      for (int k = 0; k < 4; k++)
         w[k] = fbits(arr[17][i][k]);
      break;
   case 10:
      w[0] = fbits(f4[i][1]), w[1] = fbits(f2[1023 - i][0]), w[2] = 0, w[3] = fbits(f4[i][0]);
      break;
   case 11:
      w[0] = r8[i], w[1] = 0, w[2] = 0, w[3] = 1;
      break;
   case 12:
      w[0] = r16[i], w[1] = 0, w[2] = 0, w[3] = 1;
      break;
   case 13:
      for (int k = 0; k < 4; k++)
         w[k] = u8[i][k];
      break;
   case 14:
      w[0] = rg32[i][0], w[1] = rg32[i][1], w[2] = 0, w[3] = 1;
      break;
   default: { /* r8[i] indexes r16 and, times 3 plus 1, u8: both in bounds (255 * 3 + 1 < N) */
      const unsigned idx = r8[i];
      w[0] = r16[idx], w[1] = u8[idx * 3 + 1][1], w[2] = u8[idx * 3 + 1][2], w[3] = idx;
      break;
   }
   }
}

int
main(int argc, char **argv)
{
   const char *dir = argc > 1 ? argv[1] : ".";

   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
   };
   VkInstance inst;
   CHECK(vkCreateInstance(&ici, NULL, &inst));
   uint32_t npd = 1;
   VkResult er = vkEnumeratePhysicalDevices(inst, &npd, &pd);
   if ((er != VK_SUCCESS && er != VK_INCOMPLETE) || npd == 0) {
      fprintf(stderr, "no physical device\n");
      return 2;
   }
   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(pd, &props);
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   VkPhysicalDeviceFeatures have;
   vkGetPhysicalDeviceFeatures(pd, &have);
   printf("device: %s, driverVersion 0x%x, robustBufferAccess %s\n", props.deviceName,
          props.driverVersion, have.robustBufferAccess ? "on" : "not supported");

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0,
      .queueCount = 1, .pQueuePriorities = &prio,
   };
   VkPhysicalDeviceFeatures feat = {.robustBufferAccess = have.robustBufferAccess};
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci, .pEnabledFeatures = &feat,
   };
   CHECK(vkCreateDevice(pd, &dci, NULL, &dev));
   VkQueue q;
   vkGetDeviceQueue(dev, 0, 0, &q);

   /* The data */
   for (int i = 0; i < N; i++) {
      for (int k = 0; k < 4; k++) {
         f4[i][k] = rnd_float(), img[i][k] = rnd_float();
         u8[i][k] = rnd(), bgra[i][k] = rnd(), s8[i][k] = (int8_t)rnd();
      }
      for (int k = 0; k < 2; k++) {
         f2[i][k] = rnd_float();
         uint16_t h = rnd() & 0xffff;
         if (((h >> 10) & 31) == 31) /* no Inf or NaN */
            h &= ~0x4000;
         h2[i][k] = h;
      }
      u32[i] = rnd();
      r8[i] = rnd(), r16[i] = rnd(), rg32[i][0] = rnd(), rg32[i][1] = rnd();
   }
   for (int a = 0; a < NARR; a++)
      for (int i = 0; i < N; i++)
         for (int k = 0; k < 4; k++)
            arr[a][i][k] = rnd_float();

   const VkFormatFeatureFlags uni = VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT;
   bool skip[NCASES] = {0};
   const bool have_bgra = supported(VK_FORMAT_B8G8R8A8_UNORM, uni);
   skip[6] = !have_bgra;
   skip[7] = !supported(VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT);

   /* The formats of cases 11-14; a case whose format the driver does not offer is skipped
    * (its view is made in R8G8B8A8_UNORM, to fill the binding) */
   static const VkFormat ufmt[4] = {VK_FORMAT_R8_UINT, VK_FORMAT_R16_UINT,
                                    VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R32G32_UINT};
   bool have_u[4];
   for (int k = 0; k < 4; k++)
      have_u[k] = supported(ufmt[k], uni), skip[11 + k] = !have_u[k];
   skip[15] = !have_u[0] || !have_u[1] || !have_u[2];

   struct tbuf tb[NBIND];
   tb[0] = make_tbuf(f4, sizeof(f4), VK_FORMAT_R32G32B32A32_SFLOAT);
   tb[1] = make_tbuf(f2, sizeof(f2), VK_FORMAT_R32G32_SFLOAT);
   tb[2] = make_tbuf(u8, sizeof(u8), VK_FORMAT_R8G8B8A8_UNORM);
   tb[3] = make_tbuf(h2, sizeof(h2), VK_FORMAT_R16G16_SFLOAT);
   tb[4] = make_tbuf(u32, sizeof(u32), VK_FORMAT_R32_UINT);
   tb[5] = make_tbuf(s8, sizeof(s8), VK_FORMAT_R8G8B8A8_SINT);
   tb[6] = make_tbuf(bgra, sizeof(bgra),
                     have_bgra ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM);
   tb[7] = make_tbuf(img, sizeof(img), VK_FORMAT_R32G32B32A32_SFLOAT);
   tb[8] = tb[0]; /* binding 8 is the array, below */
   tb[9] = make_tbuf(r8, sizeof(r8), have_u[0] ? ufmt[0] : VK_FORMAT_R8G8B8A8_UNORM);
   tb[10] = make_tbuf(r16, sizeof(r16), have_u[1] ? ufmt[1] : VK_FORMAT_R8G8B8A8_UNORM);
   tb[11] = make_tbuf(u8, sizeof(u8), have_u[2] ? ufmt[2] : VK_FORMAT_R8G8B8A8_UNORM);
   tb[12] = make_tbuf(rg32, sizeof(rg32), have_u[3] ? ufmt[3] : VK_FORMAT_R8G8B8A8_UNORM);
   struct tbuf ta[NARR];
   VkBufferView av[NARR];
   for (int a = 0; a < NARR; a++) {
      ta[a] = make_tbuf(arr[a], sizeof(arr[a]), VK_FORMAT_R32G32B32A32_SFLOAT);
      av[a] = ta[a].v;
   }

   /* Descriptors */
   VkDescriptorSetLayoutBinding lb[NBIND];
   for (int i = 0; i < NBIND; i++)
      lb[i] = (VkDescriptorSetLayoutBinding){
         .binding = i, .descriptorCount = i == 8 ? NARR : 1,
         .descriptorType = i == 7 ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER
                                  : VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,
         .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
      };
   VkDescriptorSetLayoutCreateInfo dslci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = NBIND,
      .pBindings = lb,
   };
   VkDescriptorSetLayout dsl;
   CHECK(vkCreateDescriptorSetLayout(dev, &dslci, NULL, &dsl));
   VkDescriptorPoolSize ps[2] = {
      {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, NBIND - 2 + NARR},
      {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 1},
   };
   VkDescriptorPoolCreateInfo dpci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 2,
      .pPoolSizes = ps,
   };
   VkDescriptorPool dp;
   CHECK(vkCreateDescriptorPool(dev, &dpci, NULL, &dp));
   VkDescriptorSetAllocateInfo dsai = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp,
      .descriptorSetCount = 1, .pSetLayouts = &dsl,
   };
   VkDescriptorSet ds;
   CHECK(vkAllocateDescriptorSets(dev, &dsai, &ds));
   VkWriteDescriptorSet wr[NBIND];
   for (int i = 0; i < NBIND; i++)
      wr[i] = (VkWriteDescriptorSet){
         .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = i,
         .descriptorCount = lb[i].descriptorCount, .descriptorType = lb[i].descriptorType,
         .pTexelBufferView = i == 8 ? av : &tb[i].v,
      };
   vkUpdateDescriptorSets(dev, NBIND, wr, 0, NULL);

   /* Target */
   const VkFormat tfmt = VK_FORMAT_R32G32B32A32_UINT;
   VkImageCreateInfo imci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
      .format = tfmt, .extent = {W, H, 1}, .mipLevels = 1, .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage image;
   CHECK(vkCreateImage(dev, &imci, NULL, &image));
   VkMemoryRequirements ireq;
   vkGetImageMemoryRequirements(dev, image, &ireq);
   VkMemoryAllocateInfo iai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = ireq.size,
      .memoryTypeIndex = mem_type(ireq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
   };
   VkDeviceMemory imem;
   CHECK(vkAllocateMemory(dev, &iai, NULL, &imem));
   CHECK(vkBindImageMemory(dev, image, imem, 0));
   VkImageViewCreateInfo vci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image,
      .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = tfmt,
      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
   };
   VkImageView view;
   CHECK(vkCreateImageView(dev, &vci, NULL, &view));
   VkAttachmentDescription att = {
      .format = tfmt, .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
   };
   VkAttachmentReference cref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
   VkSubpassDescription sub = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1,
      .pColorAttachments = &cref,
   };
   VkSubpassDependency dep = {
      .srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL,
      .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
      .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
      .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
   };
   VkRenderPassCreateInfo rpci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1,
      .pAttachments = &att, .subpassCount = 1, .pSubpasses = &sub, .dependencyCount = 1,
      .pDependencies = &dep,
   };
   VkRenderPass rp;
   CHECK(vkCreateRenderPass(dev, &rpci, NULL, &rp));
   VkFramebufferCreateInfo fbci = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = rp,
      .attachmentCount = 1, .pAttachments = &view, .width = W, .height = H, .layers = 1,
   };
   VkFramebuffer fb;
   CHECK(vkCreateFramebuffer(dev, &fbci, NULL, &fb));

   /* Pipelines, one per case */
   VkPushConstantRange pcr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4};
   VkPipelineLayoutCreateInfo plci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
      .pSetLayouts = &dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr,
   };
   VkPipelineLayout pl;
   CHECK(vkCreatePipelineLayout(dev, &plci, NULL, &pl));
   VkShaderModule vs = load_spv(dir, "tb.vert.spv"), fs = load_spv(dir, "tb.frag.spv");
   VkPipelineVertexInputStateCreateInfo vis = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
   };
   VkPipelineInputAssemblyStateCreateInfo ias = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
   };
   VkViewport vp = {0, 0, W, H, 0, 1};
   VkRect2D sc = {{0, 0}, {W, H}};
   VkPipelineViewportStateCreateInfo vps = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1,
      .pViewports = &vp, .scissorCount = 1, .pScissors = &sc,
   };
   VkPipelineRasterizationStateCreateInfo rs = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
      .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
      .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1.0f,
   };
   VkPipelineMultisampleStateCreateInfo ms = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
      .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
   };
   VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = 0xf};
   VkPipelineColorBlendStateCreateInfo cbs = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
      .attachmentCount = 1, .pAttachments = &cba,
   };
   VkPipeline pipe[NCASES];
   for (int c = 0; c < NCASES; c++) {
      int32_t cv = c;
      VkSpecializationMapEntry me = {0, 0, 4};
      VkSpecializationInfo si = {1, &me, 4, &cv};
      VkPipelineShaderStageCreateInfo stages[2] = {
         {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
         {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main",
          .pSpecializationInfo = &si},
      };
      VkGraphicsPipelineCreateInfo gpci = {
         .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2,
         .pStages = stages, .pVertexInputState = &vis, .pInputAssemblyState = &ias,
         .pViewportState = &vps, .pRasterizationState = &rs, .pMultisampleState = &ms,
         .pColorBlendState = &cbs, .layout = pl, .renderPass = rp,
      };
      CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpci, NULL, &pipe[c]));
   }

   struct buf rb = make_buffer(W * H * 16, VK_BUFFER_USAGE_TRANSFER_DST_BIT, NULL);
   VkCommandPoolCreateInfo cpci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = 0,
   };
   VkCommandPool pool;
   CHECK(vkCreateCommandPool(dev, &cpci, NULL, &pool));
   VkCommandBufferAllocateInfo cbai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1,
   };
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(dev, &cbai, &cb));
   VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
   VkFence fence;
   CHECK(vkCreateFence(dev, &fci, NULL, &fence));

   int fails = 0, ran = 0;
   for (int c = 0; c < NCASES; c++) {
      if (skip[c]) {
         printf("case %2d %-30s skipped (format not supported)\n", c, case_name[c]);
         continue;
      }
      ran++;
      CHECK(vkResetCommandBuffer(cb, 0));
      VkCommandBufferBeginInfo bi = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
         .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
      };
      CHECK(vkBeginCommandBuffer(cb, &bi));
      VkClearValue clear = {.color = {.uint32 = {0xdeadbeef, 0xdeadbeef, 0xdeadbeef, 0xdeadbeef}}};
      VkRenderPassBeginInfo rpbi = {
         .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp,
         .framebuffer = fb, .renderArea = {{0, 0}, {W, H}}, .clearValueCount = 1,
         .pClearValues = &clear,
      };
      vkCmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
      vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe[c]);
      vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &ds, 0, NULL);
      const int32_t sel = 5;
      vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4, &sel);
      vkCmdDraw(cb, 3, 1, 0, 0);
      vkCmdEndRenderPass(cb);
      VkBufferImageCopy reg = {
         .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
         .imageExtent = {W, H, 1},
      };
      vkCmdCopyImageToBuffer(cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.b, 1, &reg);
      VkMemoryBarrier mb = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
         .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
      };
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                           &mb, 0, NULL, 0, NULL);
      CHECK(vkEndCommandBuffer(cb));
      VkSubmitInfo si = {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb,
      };
      CHECK(vkResetFences(dev, 1, &fence));
      CHECK(vkQueueSubmit(q, 1, &si, fence));
      CHECK(vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull));

      const uint32_t *px = rb.map;
      int wrong = 0, first = -1;
      for (int i = 0; i < N; i++) {
         uint32_t w[4];
         int tol;
         expect(c, i, w, &tol);
         for (int k = 0; k < 4; k++) {
            const int64_t d = (int64_t)px[i * 4 + k] - (int64_t)w[k];
            if (d > tol || d < -tol) {
               wrong++;
               if (first < 0)
                  first = i * 4 + k;
               break;
            }
         }
      }
      /* Past the end: a hash and the first texel */
      uint32_t h = 2166136261u;
      for (int i = N * 4; i < W * H * 4; i++)
         h = (h ^ px[i]) * 16777619u;
      printf("case %2d %-30s %s", c, case_name[c], wrong ? "WRONG" : "ok");
      if (wrong) {
         uint32_t w[4];
         int tol;
         expect(c, first / 4, w, &tol);
         printf(" (%d texels; texel %d got %08x %08x %08x %08x want %08x %08x %08x %08x)", wrong,
                first / 4, px[first / 4 * 4], px[first / 4 * 4 + 1], px[first / 4 * 4 + 2],
                px[first / 4 * 4 + 3], w[0], w[1], w[2], w[3]);
      }
      printf(" | past the end: hash %08x, first %08x %08x %08x %08x\n", h, px[N * 4],
             px[N * 4 + 1], px[N * 4 + 2], px[N * 4 + 3]);
      fails += wrong != 0;
   }
   printf("%s: %d of %d cases wrong\n", fails ? "FAIL" : "PASS", fails, ran);
   vkDeviceWaitIdle(dev);
   return fails ? 1 : 0;
}
