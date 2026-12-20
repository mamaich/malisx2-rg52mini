/*
 * cptest: do image-to-image copies between tiled images come out right, and
 * how long do they take? For blocks of 1, 2, 4, 8 and 16 bytes (R8_UINT,
 * R8G8_UINT, R8G8B8A8_UINT, R16G16B16A16_UINT, R32G32B32A32_UINT) and the
 * compressed BC1 (8) and BC3 (16) when the GPU has them, two 256x416-block
 * images with two layers and two levels (transfer usage only, so tiled, not
 * AFBC) are filled with random bytes by vkCmdCopyBufferToImage. Then copy
 * cases run on them: whole level, 8- and 4-aligned spots, ragged sizes,
 * unaligned spots, mixed alignment, both layers, level 1. After each case
 * the whole destination goes back to a buffer by vkCmdCopyImageToBuffer and
 * must match the CPU's model byte for byte (case "upload" checks the source
 * the same way first). Exit status 0 when every case matched.
 *
 * Timing (time_copies), to compare drivers: a 240x400-block copy at (0, 0)
 * and an 8x8 one (the cost of a copy job itself), 100 times in a command
 * buffer, with a transfer barrier after each and without; the 240x400
 * blocks into a buffer (vkCmdCopyImageToBuffer) with barriers. Each after a
 * round that wakes the GPU clock up (devfreq), timed by GPU timestamps (CPU
 * time around the submit when the queue has none), printed per format
 * with the lowest GPU clock seen. malisx2 since 20.12.2026 copies aligned
 * 4x4 and 8x8 groups of blocks of up to 8 bytes per invocation
 * (MALI_META_COPY_GROUP4/8) and reads tiled 32-bit colour into a buffer
 * through the texture unit (upstream 0d5cc6c).
 *
 * Build (on the PC): clang-19 --target=aarch64-linux-gnu --sysroot=<sysroot>
 *   -I<mesa>/include -O2 cptest.c -o cptest -l:libvulkan.so.1 --ld-path=/usr/bin/ld.lld-19
 * Run: DARKOS_VULKAN=<driver .so> ./cptest
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan.h>

#define WB 256 /* image extent in blocks */
#define HB 416
#define LAYERS 2
#define LEVELS 2
#define REPS 100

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
static VkQueue q;
static VkCommandBuffer cb;
static VkFence fence;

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
   uint8_t *map;
};

static struct buf
make_buffer(VkDeviceSize size, VkBufferUsageFlags usage)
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
   CHECK(vkMapMemory(dev, r.m, 0, VK_WHOLE_SIZE, 0, (void **)&r.map));
   memset(r.map, 0, size);
   return r;
}

static void
free_buffer(struct buf *b)
{
   vkDestroyBuffer(dev, b->b, NULL);
   vkFreeMemory(dev, b->m, NULL);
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

struct fmt {
   VkFormat f;
   const char *name;
   unsigned bytes, bw; /* block bytes, block width = height in texels */
};

static const struct fmt fmts[] = {
   {VK_FORMAT_R8_UINT, "R8_UINT", 1, 1},
   {VK_FORMAT_R8G8_UINT, "R8G8_UINT", 2, 1},
   {VK_FORMAT_R8G8B8A8_UINT, "R8G8B8A8_UINT", 4, 1},
   {VK_FORMAT_R16G16B16A16_UINT, "R16G16B16A16_UINT", 8, 1},
   {VK_FORMAT_R32G32B32A32_UINT, "R32G32B32A32_UINT", 16, 1},
   {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, "BC1_RGBA_UNORM", 8, 4},
   {VK_FORMAT_BC3_UNORM_BLOCK, "BC3_UNORM", 16, 4},
};

/* A copy case, in blocks */
struct ccase {
   const char *name;
   unsigned level, layers;
   int sx, sy, dx, dy;
   unsigned w, h;
};

static const struct ccase cases[] = {
   {"whole level 0, layer 0", 0, 1, 0, 0, 0, 0, WB, HB},
   {"8-aligned 120x88", 0, 1, 8, 16, 24, 8, 120, 88},
   {"4-aligned 36x28", 0, 1, 4, 12, 20, 4, 36, 28},
   {"ragged 61x37 at 8-aligned", 0, 1, 8, 8, 16, 0, 61, 37},
   {"unaligned 50x30", 0, 1, 3, 5, 10, 1, 50, 30},
   {"src 8-aligned, dst 4-aligned", 0, 1, 8, 8, 12, 8, 40, 40},
   {"two layers 64x64", 0, 2, 0, 16, 16, 16, 64, 64},
   {"level 1, 100x100", 1, 1, 0, 0, 8, 8, 100, 100},
   {"right and bottom edge 45x51", 0, 1, 200, 360, WB - 45, HB - 51, 45, 51},
};
#define NCASES (sizeof(cases) / sizeof(cases[0]))

/* Level l of a WB x HB-block image: its extent in blocks */
static unsigned
lw(unsigned l)
{
   return WB >> l;
}
static unsigned
lh(unsigned l)
{
   return HB >> l;
}

/* CPU model of an image: levels, then layers, rows of blocks */
static size_t
level_offset(const struct fmt *f, unsigned l)
{
   size_t o = 0;
   for (unsigned i = 0; i < l; i++)
      o += (size_t)lw(i) * lh(i) * f->bytes * LAYERS;
   return o;
}

static size_t
model_size(const struct fmt *f)
{
   return level_offset(f, LEVELS);
}

static uint8_t *
model_block(uint8_t *m, const struct fmt *f, unsigned l, unsigned layer, unsigned x, unsigned y)
{
   return m + level_offset(f, l) + (((size_t)layer * lh(l) + y) * lw(l) + x) * f->bytes;
}

static void
begin(void)
{
   CHECK(vkResetCommandBuffer(cb, 0));
   VkCommandBufferBeginInfo bi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   CHECK(vkBeginCommandBuffer(cb, &bi));
}

static void
barrier(VkPipelineStageFlags dst_stage, VkAccessFlags dst_access)
{
   VkMemoryBarrier mb = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
      .dstAccessMask = dst_access,
   };
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, dst_stage, 0, 1, &mb, 0, NULL, 0,
                        NULL);
}

static void
submit(void)
{
   CHECK(vkEndCommandBuffer(cb));
   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb,
   };
   CHECK(vkResetFences(dev, 1, &fence));
   CHECK(vkQueueSubmit(q, 1, &si, fence));
   CHECK(vkWaitForFences(dev, 1, &fence, VK_TRUE, 10000000000ull));
}

/* Buffer <-> image regions for every level and layer; the buffer is laid
 * out as the model. */
static unsigned
all_regions(const struct fmt *f, VkBufferImageCopy *r)
{
   unsigned n = 0;
   for (unsigned l = 0; l < LEVELS; l++)
      r[n++] = (VkBufferImageCopy){
         .bufferOffset = level_offset(f, l),
         .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, LAYERS},
         .imageExtent = {lw(l) * f->bw, lh(l) * f->bw, 1},
      };
   return n;
}

/* The first differing block, or -1 */
static long
compare(const uint8_t *got, const uint8_t *want, const struct fmt *f, long *count)
{
   long first = -1;
   *count = 0;
   const size_t blocks = model_size(f) / f->bytes;
   for (size_t i = 0; i < blocks; i++) {
      if (memcmp(got + i * f->bytes, want + i * f->bytes, f->bytes)) {
         if (first < 0)
            first = i;
         ++*count;
      }
   }
   return first;
}

static void
where(const struct fmt *f, long block, char *out, size_t n)
{
   for (unsigned l = 0; l < LEVELS; l++) {
      const long per = (long)lw(l) * lh(l) * LAYERS;
      if (block < per) {
         const long layer = block / ((long)lw(l) * lh(l)), r = block % ((long)lw(l) * lh(l));
         snprintf(out, n, "level %u layer %ld block (%ld, %ld)", l, layer, r % lw(l), r / lw(l));
         return;
      }
      block -= per;
   }
   snprintf(out, n, "?");
}

/* The GPU clock now in MHz (devfreq simple_ondemand on the RG52 Mini: 300
 * idle, up to 900 or 1000 busy), 0 when unknown. */
static unsigned
gpu_mhz(void)
{
   FILE *f = fopen("/sys/class/devfreq/ff320000.gpu/cur_freq", "r");
   unsigned long v = 0;
   if (f) {
      if (fscanf(f, "%lu", &v) != 1)
         v = 0;
      fclose(f);
   }
   return v / 1000000;
}

/* The best time of one w x h-block copy at (0, 0) (into dst_buf, tightly
 * packed, when it is not null) over three rounds of
 * REPS copies in a command buffer: with a barrier after each copy (each
 * waits for the one before), or without (the copies may overlap; the
 * destination's content is then undefined, which the timing does not look
 * at). A first round, not counted, wakes the GPU clock up; *mhz is the
 * lowest clock read after a counted round. GPU timestamps when qp is a
 * query pool, else CPU time around the submit. */
static double
time_copies(VkImage src, VkImage dst, VkBuffer dst_buf, const struct fmt *f, unsigned w,
            unsigned h, bool with_barrier, VkQueryPool qp, float period, unsigned *mhz)
{
   const VkBufferImageCopy bc = {
      .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
      .imageExtent = {w * f->bw, h * f->bw, 1},
   };
   const VkImageCopy tc = {
      .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
      .extent = {w * f->bw, h * f->bw, 1},
   };
   double best = 1e30;
   *mhz = ~0u;
   for (int round = -1; round < 3; round++) {
      begin();
      if (qp) {
         vkCmdResetQueryPool(cb, qp, 0, 2);
         vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp, 0);
      }
      for (int r = 0; r < REPS; r++) {
         if (dst_buf)
            vkCmdCopyImageToBuffer(cb, src, VK_IMAGE_LAYOUT_GENERAL, dst_buf, 1, &bc);
         else
            vkCmdCopyImage(cb, src, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1,
                           &tc);
         if (with_barrier)
            barrier(VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
      }
      if (qp)
         vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 1);
      struct timespec t0, t1;
      clock_gettime(CLOCK_MONOTONIC, &t0);
      submit();
      clock_gettime(CLOCK_MONOTONIC, &t1);
      double ms = (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
      if (qp) {
         uint64_t t[2];
         CHECK(vkGetQueryPoolResults(dev, qp, 0, 2, sizeof(t), t, 8,
                                     VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
         ms = (double)(t[1] - t[0]) * period / 1e6;
      }
      if (round < 0)
         continue;
      const unsigned m = gpu_mhz();
      *mhz = m < *mhz ? m : *mhz;
      best = ms < best ? ms : best;
   }
   return best / REPS;
}

int
main(void)
{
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
   uint32_t nqf = 1;
   VkQueueFamilyProperties qfp;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &nqf, &qfp);
   const bool ts = qfp.timestampValidBits > 0;
   printf("device: %s, driverVersion 0x%x, timestamps %s\n", props.deviceName,
          props.driverVersion, ts ? "yes" : "no (CPU time)");

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0,
      .queueCount = 1, .pQueuePriorities = &prio,
   };
   VkPhysicalDeviceFeatures have, feat = {0};
   vkGetPhysicalDeviceFeatures(pd, &have);
   feat.textureCompressionBC = have.textureCompressionBC;
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci, .pEnabledFeatures = &feat,
   };
   CHECK(vkCreateDevice(pd, &dci, NULL, &dev));
   vkGetDeviceQueue(dev, 0, 0, &q);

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
   CHECK(vkAllocateCommandBuffers(dev, &cbai, &cb));
   VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
   CHECK(vkCreateFence(dev, &fci, NULL, &fence));
   VkQueryPool qp = VK_NULL_HANDLE;
   if (ts) {
      VkQueryPoolCreateInfo qpci = {
         .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP,
         .queryCount = 2,
      };
      CHECK(vkCreateQueryPool(dev, &qpci, NULL, &qp));
   }

   int fails = 0, ran = 0;
   for (unsigned fi = 0; fi < sizeof(fmts) / sizeof(fmts[0]); fi++) {
      const struct fmt *f = &fmts[fi];
      VkFormatProperties fp;
      vkGetPhysicalDeviceFormatProperties(pd, f->f, &fp);
      const VkFormatFeatureFlags want =
         VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
      if ((fp.optimalTilingFeatures & want) != want ||
          (f->bw > 1 && !feat.textureCompressionBC)) {
         printf("%-18s skipped (not supported)\n", f->name);
         continue;
      }

      VkImage img[2];
      VkDeviceMemory imem[2];
      for (int i = 0; i < 2; i++) {
         VkImageCreateInfo imci = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
            .format = f->f, .extent = {WB * f->bw, HB * f->bw, 1}, .mipLevels = LEVELS,
            .arrayLayers = LAYERS, .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
         };
         CHECK(vkCreateImage(dev, &imci, NULL, &img[i]));
         VkMemoryRequirements req;
         vkGetImageMemoryRequirements(dev, img[i], &req);
         VkMemoryAllocateInfo ai = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
            .memoryTypeIndex = mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
         };
         CHECK(vkAllocateMemory(dev, &ai, NULL, &imem[i]));
         CHECK(vkBindImageMemory(dev, img[i], imem[i], 0));
      }
      const size_t size = model_size(f);
      uint8_t *model[2] = {malloc(size), malloc(size)};
      struct buf up[2] = {make_buffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT),
                          make_buffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT)};
      struct buf rb = make_buffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
      for (int i = 0; i < 2; i++) {
         for (size_t k = 0; k < size; k++)
            model[i][k] = rnd();
         memcpy(up[i].map, model[i], size);
      }
      VkBufferImageCopy regs[LEVELS];
      const unsigned nreg = all_regions(f, regs);

      /* Upload both, read the source back */
      begin();
      VkImageMemoryBarrier ib[2];
      for (int i = 0; i < 2; i++)
         ib[i] = (VkImageMemoryBarrier){
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img[i],
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, LEVELS, 0, LAYERS},
         };
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           0, 0, NULL, 0, NULL, 2, ib);
      for (int i = 0; i < 2; i++)
         vkCmdCopyBufferToImage(cb, up[i].b, img[i], VK_IMAGE_LAYOUT_GENERAL, nreg, regs);
      barrier(VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
      vkCmdCopyImageToBuffer(cb, img[0], VK_IMAGE_LAYOUT_GENERAL, rb.b, nreg, regs);
      barrier(VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
      submit();
      long count, first = compare(rb.map, model[0], f, &count);
      char at[96] = "";
      if (first >= 0)
         where(f, first, at, sizeof(at));
      printf("%-18s %-30s %s", f->name, "upload", first < 0 ? "ok\n" : "WRONG");
      if (first >= 0)
         printf(" (%ld blocks, first at %s)\n", count, at);
      fails += first >= 0;
      ran++;

      for (unsigned c = 0; c < NCASES; c++) {
         const struct ccase *k = &cases[c];
         VkImageCopy ic = {
            .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, k->level, 0, k->layers},
            .srcOffset = {k->sx * f->bw, k->sy * f->bw, 0},
            .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, k->level, 0, k->layers},
            .dstOffset = {k->dx * f->bw, k->dy * f->bw, 0},
            .extent = {k->w * f->bw, k->h * f->bw, 1},
         };
         begin();
         vkCmdCopyImage(cb, img[0], VK_IMAGE_LAYOUT_GENERAL, img[1], VK_IMAGE_LAYOUT_GENERAL, 1,
                        &ic);
         barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
         vkCmdCopyImageToBuffer(cb, img[1], VK_IMAGE_LAYOUT_GENERAL, rb.b, nreg, regs);
         barrier(VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
         submit();
         for (unsigned z = 0; z < k->layers; z++)
            for (unsigned y = 0; y < k->h; y++)
               memcpy(model_block(model[1], f, k->level, z, k->dx, k->dy + y),
                      model_block(model[0], f, k->level, z, k->sx, k->sy + y), k->w * f->bytes);
         first = compare(rb.map, model[1], f, &count);
         if (first >= 0)
            where(f, first, at, sizeof(at));
         printf("%-18s %-30s %s", f->name, k->name, first < 0 ? "ok\n" : "WRONG");
         if (first >= 0)
            printf(" (%ld blocks, first at %s)\n", count, at);
         fails += first >= 0;
         ran++;
      }

      /* Timing */
      const float period = props.limits.timestampPeriod;
      double t_big[2], t_small[2];
      unsigned mhz = ~0u, m;
      for (int nb = 0; nb < 2; nb++) {
         t_big[nb] = time_copies(img[0], img[1], NULL, f, 240, 400, !nb, qp, period, &m);
         mhz = m < mhz ? m : mhz;
         t_small[nb] = time_copies(img[0], img[1], NULL, f, 8, 8, !nb, qp, period, &m);
         mhz = m < mhz ? m : mhz;
      }
      const double t_rb = time_copies(img[0], NULL, rb.b, f, 240, 400, true, qp, period, &m);
      mhz = m < mhz ? m : mhz;
      printf("%-18s one 240x400-block copy %.3f ms (with a barrier after each) %.3f ms "
             "(without), 8x8 %.3f / %.3f ms; to a buffer %.3f ms; GPU clock at least %u MHz\n",
             f->name, t_big[0], t_big[1], t_small[0], t_small[1], t_rb, mhz);

      free(model[0]);
      free(model[1]);
      free_buffer(&up[0]);
      free_buffer(&up[1]);
      free_buffer(&rb);
      for (int i = 0; i < 2; i++) {
         vkDestroyImage(dev, img[i], NULL);
         vkFreeMemory(dev, imem[i], NULL);
      }
   }
   printf("%s: %d of %d cases wrong\n", fails ? "FAIL" : "PASS", fails, ran);
   vkDeviceWaitIdle(dev);
   return fails ? 1 : 0;
}
