/*
 * rbtest: do 16- and 32-bit colour images uploaded by vkCmdCopyBufferToImage
 * sample with their channels in place? On v7 such sampled images are AFBC
 * (MALISX2_V7_AFBC_FMT: B8G8R8A8 and the 565 formats too), and the upload is
 * a render pass through the tile buffer. For each format random texels go
 * into a 128x96 image (whole; smaller than 64 texels either way it would not
 * be AFBC), then other random texels into a 21x13 rectangle at (5,9) (a
 * partial upload: the superblocks it touches are reloaded outside it).
 * vkCmdBlitImage (nearest, same size) turns the image into R8G8B8A8, which
 * the texture unit decodes; both images go back to buffers. The texels must
 * come back bit for bit, and the R8G8B8A8 copy must match a CPU decode
 * within TOL (default 2: UNORM conversions may round either way). Exit
 * status 0 when everything matched.
 *
 * Build (on the PC): clang-19 --target=aarch64-linux-gnu --sysroot=<sysroot>
 *   -I<mesa>/include -O2 rbtest.c -o rbtest -l:libvulkan.so.1 --ld-path=/usr/bin/ld.lld-19
 * Run on the console: DARKOS_VULKAN=<driver .so> [MALISX2_LOG_IMAGES=1] ./rbtest
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define W 128
#define H 96
#define RX 5
#define RY 9
#define RW 21
#define RH 13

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
   fprintf(stderr, "no memory type for bits 0x%x flags 0x%x\n", bits, want);
   exit(2);
}

static VkDeviceMemory
alloc_for(VkMemoryRequirements req, VkMemoryPropertyFlags want)
{
   VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size,
                              mem_type(req.memoryTypeBits, want)};
   VkDeviceMemory m;
   CHECK(vkAllocateMemory(dev, &ai, NULL, &m));
   return m;
}

static VkBuffer
host_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkDeviceMemory *mem, void **map)
{
   VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
   bi.size = size;
   bi.usage = usage;
   VkBuffer b;
   CHECK(vkCreateBuffer(dev, &bi, NULL, &b));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(dev, b, &req);
   *mem = alloc_for(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   CHECK(vkBindBufferMemory(dev, b, *mem, 0));
   CHECK(vkMapMemory(dev, *mem, 0, VK_WHOLE_SIZE, 0, map));
   return b;
}

static VkImage
image(VkFormat f, VkImageUsageFlags usage, VkDeviceMemory *mem)
{
   VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
   ci.imageType = VK_IMAGE_TYPE_2D;
   ci.format = f;
   ci.extent = (VkExtent3D){W, H, 1};
   ci.mipLevels = 1;
   ci.arrayLayers = 1;
   ci.samples = VK_SAMPLE_COUNT_1_BIT;
   ci.tiling = VK_IMAGE_TILING_OPTIMAL;
   ci.usage = usage;
   ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
   VkImage img;
   CHECK(vkCreateImage(dev, &ci, NULL, &img));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(dev, img, &req);
   *mem = alloc_for(req, 0);
   CHECK(vkBindImageMemory(dev, img, *mem, 0));
   return img;
}

static void
barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to,
        VkPipelineStageFlags src, VkAccessFlags srca, VkPipelineStageFlags dst, VkAccessFlags dsta)
{
   VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
   b.srcAccessMask = srca;
   b.dstAccessMask = dsta;
   b.oldLayout = from;
   b.newLayout = to;
   b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   b.image = img;
   b.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
   vkCmdPipelineBarrier(cb, src, dst, 0, 0, NULL, 0, NULL, 1, &b);
}

/* A texel's channels as R, G, B, A in 0..255 (exact UNORM conversion). */
enum kind { K_R5G6B5, K_B5G6R5, K_RGBA8, K_BGRA8 };

static int
unorm8(unsigned v, unsigned bits)
{
   const unsigned max = (1u << bits) - 1;
   return (int)((v * 255 + max / 2) / max);
}

static void
decode(enum kind k, const uint8_t *p, int o[4])
{
   const unsigned v16 = p[0] | p[1] << 8;
   switch (k) {
   case K_R5G6B5: /* VK_FORMAT_R5G6B5_UNORM_PACK16: R in bits 15..11 */
      o[0] = unorm8(v16 >> 11, 5);
      o[1] = unorm8((v16 >> 5) & 63, 6);
      o[2] = unorm8(v16 & 31, 5);
      o[3] = 255;
      break;
   case K_B5G6R5: /* VK_FORMAT_B5G6R5_UNORM_PACK16: B in bits 15..11 */
      o[0] = unorm8(v16 & 31, 5);
      o[1] = unorm8((v16 >> 5) & 63, 6);
      o[2] = unorm8(v16 >> 11, 5);
      o[3] = 255;
      break;
   case K_RGBA8:
      for (int c = 0; c < 4; c++)
         o[c] = p[c];
      break;
   case K_BGRA8:
      o[0] = p[2];
      o[1] = p[1];
      o[2] = p[0];
      o[3] = p[3];
      break;
   }
}

static const struct {
   VkFormat f;
   const char *name;
   unsigned bs;
   enum kind k;
} formats[] = {
   {VK_FORMAT_R5G6B5_UNORM_PACK16, "R5G6B5_UNORM_PACK16", 2, K_R5G6B5},
   {VK_FORMAT_B5G6R5_UNORM_PACK16, "B5G6R5_UNORM_PACK16", 2, K_B5G6R5},
   {VK_FORMAT_B8G8R8A8_UNORM, "B8G8R8A8_UNORM", 4, K_BGRA8},
   {VK_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM", 4, K_RGBA8},
};

static uint32_t rng = 0x2468ace1;
static uint8_t
rnd(void)
{
   rng ^= rng << 13;
   rng ^= rng >> 17;
   rng ^= rng << 5;
   return (uint8_t)rng;
}

int
main(void)
{
   const int tol = getenv("TOL") ? atoi(getenv("TOL")) : 2;
   VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "rbtest", 1, NULL, 0,
                            VK_API_VERSION_1_1};
   VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app};
   VkInstance inst;
   CHECK(vkCreateInstance(&ici, NULL, &inst));
   uint32_t n = 1;
   VkResult er = vkEnumeratePhysicalDevices(inst, &n, &pd);
   if ((er != VK_SUCCESS && er != VK_INCOMPLETE) || !n) {
      fprintf(stderr, "no physical device\n");
      return 2;
   }
   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(pd, &props);
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   printf("device: %s\n", props.deviceName);

   const float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio};
   VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci};
   CHECK(vkCreateDevice(pd, &dci, NULL, &dev));
   VkQueue q;
   vkGetDeviceQueue(dev, 0, 0, &q);
   VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL,
                                  VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0};
   VkCommandPool pool;
   CHECK(vkCreateCommandPool(dev, &pci, NULL, &pool));

   int failed = 0, tested = 0;
   for (unsigned fi = 0; fi < sizeof(formats) / sizeof(formats[0]); fi++) {
      const VkFormat f = formats[fi].f;
      const unsigned bs = formats[fi].bs;
      VkFormatProperties fp;
      vkGetPhysicalDeviceFormatProperties(pd, f, &fp);
      const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                        VK_FORMAT_FEATURE_BLIT_SRC_BIT |
                                        VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
                                        VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
      printf("%-20s", formats[fi].name);
      if ((fp.optimalTilingFeatures & need) != need) {
         printf(": not offered, skipped\n");
         continue;
      }
      tested++;

      /* The whole image, then the rectangle's texels (tightly packed). */
      const VkDeviceSize whole = (VkDeviceSize)W * H * bs, part = (VkDeviceSize)RW * RH * bs;
      VkDeviceMemory upm, backm, rgm, im, rgim;
      uint8_t *up, *back, *rgback;
      VkBuffer upb = host_buffer(whole + part, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &upm, (void **)&up);
      VkBuffer backb = host_buffer(whole, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &backm, (void **)&back);
      VkBuffer rgb = host_buffer((VkDeviceSize)W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rgm,
                                 (void **)&rgback);
      for (VkDeviceSize i = 0; i < whole + part; i++)
         up[i] = rnd();
      memset(back, 0xcd, whole);
      memset(rgback, 0xcd, (size_t)W * H * 4);
      /* What the image should hold afterwards. */
      uint8_t *want = malloc(whole);
      memcpy(want, up, whole);
      for (unsigned y = 0; y < RH; y++)
         memcpy(want + ((VkDeviceSize)(RY + y) * W + RX) * bs, up + whole + (VkDeviceSize)y * RW * bs,
                (size_t)RW * bs);

      /* Usage as an emulator's texture (Azahar's surfaces add the colour
       * attachment usage; v7 makes both AFBC). */
      VkImage img = image(f, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                          &im);
      VkImage rgi = image(VK_FORMAT_R8G8B8A8_UNORM,
                          VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &rgim);

      VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool,
                                         VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
      VkCommandBuffer cb;
      CHECK(vkAllocateCommandBuffers(dev, &cai, &cb));
      VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                      VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
      CHECK(vkBeginCommandBuffer(cb, &cbi));
      barrier(cb, img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_ACCESS_TRANSFER_WRITE_BIT);
      barrier(cb, rgi, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_ACCESS_TRANSFER_WRITE_BIT);
      const VkBufferImageCopy all = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                     {0, 0, 0}, {W, H, 1}};
      const VkBufferImageCopy rect = {whole, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                      {RX, RY, 0}, {RW, RH, 1}};
      vkCmdCopyBufferToImage(cb, upb, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &all);
      barrier(cb, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
      vkCmdCopyBufferToImage(cb, upb, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rect);
      barrier(cb, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
      const VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                              {{0, 0, 0}, {W, H, 1}},
                              {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                              {{0, 0, 0}, {W, H, 1}}};
      vkCmdBlitImage(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rgi,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_NEAREST);
      barrier(cb, rgi, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
      vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, backb, 1, &all);
      vkCmdCopyImageToBuffer(cb, rgi, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rgb, 1, &all);
      VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT,
                            VK_ACCESS_HOST_READ_BIT};
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                           &mb, 0, NULL, 0, NULL);
      CHECK(vkEndCommandBuffer(cb));
      VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
      VkFence fence;
      CHECK(vkCreateFence(dev, &fci, NULL, &fence));
      VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
      si.commandBufferCount = 1;
      si.pCommandBuffers = &cb;
      CHECK(vkQueueSubmit(q, 1, &si, fence));
      CHECK(vkWaitForFences(dev, 1, &fence, VK_TRUE, 10ull * 1000 * 1000 * 1000));

      unsigned raw_bad = 0, bad = 0, in_rect_bad = 0, fx = 0, fy = 0;
      int maxd = 0, got0[4] = {0}, want0[4] = {0};
      for (unsigned y = 0; y < H; y++) {
         for (unsigned x = 0; x < W; x++) {
            const VkDeviceSize o = ((VkDeviceSize)y * W + x) * bs;
            raw_bad += memcmp(want + o, back + o, bs) != 0;
            int t[4];
            decode(formats[fi].k, want + o, t);
            const uint8_t *g = rgback + ((VkDeviceSize)y * W + x) * 4;
            int d = 0;
            for (int c = 0; c < 4; c++) {
               const int dc = abs((int)g[c] - t[c]);
               d = dc > d ? dc : d;
            }
            maxd = d > maxd ? d : maxd;
            if (d > tol) {
               in_rect_bad += x >= RX && x < RX + RW && y >= RY && y < RY + RH;
               if (!bad++) {
                  fx = x;
                  fy = y;
                  for (int c = 0; c < 4; c++) {
                     got0[c] = g[c];
                     want0[c] = t[c];
                  }
               }
            }
         }
      }
      const bool ok = !raw_bad && !bad;
      printf(": texels back %u of %u differ, sampled max diff %d, %u over %d (%u in the rectangle)%s\n",
             raw_bad, W * H, maxd, bad, tol, in_rect_bad, ok ? " - ok" : " - FAILED");
      if (bad)
         printf("   first: (%u,%u) got %d %d %d %d, want %d %d %d %d\n", fx, fy, got0[0], got0[1],
                got0[2], got0[3], want0[0], want0[1], want0[2], want0[3]);
      failed += !ok;

      free(want);
      vkDestroyFence(dev, fence, NULL);
      vkFreeCommandBuffers(dev, pool, 1, &cb);
      vkDestroyImage(dev, img, NULL);
      vkDestroyImage(dev, rgi, NULL);
      vkDestroyBuffer(dev, upb, NULL);
      vkDestroyBuffer(dev, backb, NULL);
      vkDestroyBuffer(dev, rgb, NULL);
      vkFreeMemory(dev, upm, NULL);
      vkFreeMemory(dev, backm, NULL);
      vkFreeMemory(dev, rgm, NULL);
      vkFreeMemory(dev, im, NULL);
      vkFreeMemory(dev, rgim, NULL);
   }
   printf("%d formats tested, %d failed\n", tested, failed);
   vkDestroyCommandPool(dev, pool, NULL);
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   return failed ? 1 : 0;
}
