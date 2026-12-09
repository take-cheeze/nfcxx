/* vk_probe: Vulkan compute probes for a PowerVR board (docs/notes/pvr-probe.md).
 *
 *   info    the device, its driver, and whether it offers the 8-bit features
 *           (VK_KHR_shader_float16_int8, VK_KHR_8bit_storage,
 *           VK_KHR_shader_integer_dot_product)
 *   submit  does vkQueueSubmit block until the previous submit's GPU work is
 *           done? (Mesa 25.2.8's pvr_driver_queue_submit waits for it in
 *           pvr_clear_last_submits_syncs.) Also one submit carrying all the
 *           command buffers, for comparison.
 *   dot     ns per invocation per loop iteration of a compute dot product:
 *           fp32 vec4 against four packed uint8 (slope between k and 2k)
 *
 * Usage: vk_probe [-t submit,dot] [-d DEVICE] [-n INVOCATIONS] [-k K] [-m SUBMITS]
 * On Mesa's PowerVR driver export PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=1 first.
 * The shaders are SPIR-V in the shaders directory (*.spv.h; regenerate with `make spv`).
 */
#define _POSIX_C_SOURCE 200809L
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "shaders/busy.spv.h"
#include "shaders/dot_fp32.spv.h"
#include "shaders/dot_u8.spv.h"

static double now_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec / 1e3;
}

#define VKC(call)                                                                     \
	do {                                                                          \
		VkResult r_ = (call);                                                 \
		if (r_ != VK_SUCCESS) {                                               \
			printf("error: %s: VkResult %d (line %d)\n", #call, r_, __LINE__); \
			exit(1);                                                      \
		}                                                                     \
	} while (0)

static int cmp_double(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

static double median(double *v, int n)
{
	qsort(v, (size_t)n, sizeof *v, cmp_double);
	return v[n / 2];
}

struct ctx {
	VkInstance inst;
	VkPhysicalDevice pd;
	VkDevice dev;
	VkQueue q;
	uint32_t qfam;
	VkCommandPool pool;
	VkDescriptorSetLayout dsl;
	VkPipelineLayout pl;
	VkDescriptorPool dpool;
	VkDescriptorSet ds;
	VkBuffer buf[3];
	VkDeviceMemory mem[3];
	void *map[3];
	uint32_t n;
};

struct push {
	uint32_t k, n;
};

static uint32_t find_memory(struct ctx *c, uint32_t bits, VkMemoryPropertyFlags want)
{
	VkPhysicalDeviceMemoryProperties mp;
	vkGetPhysicalDeviceMemoryProperties(c->pd, &mp);
	for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
		if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want)
			return i;
	printf("error: no host-visible coherent memory\n");
	exit(1);
}

static void make_buffer(struct ctx *c, int i, VkDeviceSize size)
{
	VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
				  .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
				  .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
	VKC(vkCreateBuffer(c->dev, &bi, NULL, &c->buf[i]));
	VkMemoryRequirements mr;
	vkGetBufferMemoryRequirements(c->dev, c->buf[i], &mr);
	VkMemoryAllocateInfo ai = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.allocationSize = mr.size,
		.memoryTypeIndex = find_memory(c, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
									      VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
	};
	VKC(vkAllocateMemory(c->dev, &ai, NULL, &c->mem[i]));
	VKC(vkBindBufferMemory(c->dev, c->buf[i], c->mem[i], 0));
	VKC(vkMapMemory(c->dev, c->mem[i], 0, VK_WHOLE_SIZE, 0, &c->map[i]));
}

static VkPipeline make_pipeline(struct ctx *c, const uint32_t *code, size_t bytes)
{
	VkShaderModuleCreateInfo mi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = bytes,
					.pCode = code };
	VkShaderModule m;
	VKC(vkCreateShaderModule(c->dev, &mi, NULL, &m));
	VkComputePipelineCreateInfo pi = {
		.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
		.stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
			   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
			   .module = m,
			   .pName = "main" },
		.layout = c->pl,
	};
	VkPipeline p;
	VKC(vkCreateComputePipelines(c->dev, VK_NULL_HANDLE, 1, &pi, NULL, &p));
	vkDestroyShaderModule(c->dev, m, NULL);
	return p;
}

static VkCommandBuffer record(struct ctx *c, VkPipeline p, uint32_t k)
{
	VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
					   .commandPool = c->pool,
					   .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
					   .commandBufferCount = 1 };
	VkCommandBuffer cb;
	VKC(vkAllocateCommandBuffers(c->dev, &ai, &cb));
	VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	VKC(vkBeginCommandBuffer(cb, &bi));
	vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
	vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->pl, 0, 1, &c->ds, 0, NULL);
	struct push pc = { k, c->n };
	vkCmdPushConstants(cb, c->pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
	vkCmdDispatch(cb, (c->n + 63) / 64, 1, 1);
	VKC(vkEndCommandBuffer(cb));
	return cb;
}

static VkFence fence(struct ctx *c)
{
	VkFenceCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
	VkFence f;
	VKC(vkCreateFence(c->dev, &fi, NULL, &f));
	return f;
}

/* microseconds of submit + wait of one command buffer */
static double run_once(struct ctx *c, VkCommandBuffer cb)
{
	VkFence f = fence(c);
	VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
	double t0 = now_us();
	VKC(vkQueueSubmit(c->q, 1, &si, f));
	VKC(vkWaitForFences(c->dev, 1, &f, VK_TRUE, UINT64_MAX));
	double t = now_us() - t0;
	vkDestroyFence(c->dev, f, NULL);
	return t;
}

static int has_ext(VkExtensionProperties *e, uint32_t n, const char *name)
{
	for (uint32_t i = 0; i < n; i++)
		if (!strcmp(e[i].extensionName, name))
			return 1;
	return 0;
}

static void init(struct ctx *c, int devi, uint32_t n)
{
	VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "vk_probe",
				  .apiVersion = VK_API_VERSION_1_0 };
	VkInstanceCreateInfo ii = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
	VKC(vkCreateInstance(&ii, NULL, &c->inst));
	uint32_t npd = 0;
	VKC(vkEnumeratePhysicalDevices(c->inst, &npd, NULL));
	if (npd == 0) {
		printf("error: no Vulkan device (on Mesa's PowerVR driver: export PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=1)\n");
		exit(1);
	}
	VkPhysicalDevice *pds = calloc(npd, sizeof *pds);
	VKC(vkEnumeratePhysicalDevices(c->inst, &npd, pds));
	for (uint32_t i = 0; i < npd; i++) {
		VkPhysicalDeviceProperties p;
		vkGetPhysicalDeviceProperties(pds[i], &p);
		printf("info: device %u: %s (driver version 0x%x, API %u.%u)%s\n", i, p.deviceName, p.driverVersion,
		       VK_VERSION_MAJOR(p.apiVersion), VK_VERSION_MINOR(p.apiVersion), (int)i == devi ? "  <- used" : "");
	}
	if (devi < 0 || (uint32_t)devi >= npd) {
		printf("error: no device %d\n", devi);
		exit(1);
	}
	c->pd = pds[devi];
	free(pds);

	VkPhysicalDeviceFeatures f;
	vkGetPhysicalDeviceFeatures(c->pd, &f);
	uint32_t next = 0;
	VKC(vkEnumerateDeviceExtensionProperties(c->pd, NULL, &next, NULL));
	VkExtensionProperties *e = calloc(next ? next : 1, sizeof *e);
	VKC(vkEnumerateDeviceExtensionProperties(c->pd, NULL, &next, e));
	printf("result: features shaderInt16=%u shaderInt64=%u shaderFloat64=%u\n", f.shaderInt16, f.shaderInt64,
	       f.shaderFloat64);
	printf("result: extensions VK_KHR_shader_float16_int8=%d VK_KHR_8bit_storage=%d VK_KHR_16bit_storage=%d VK_KHR_shader_integer_dot_product=%d\n",
	       has_ext(e, next, "VK_KHR_shader_float16_int8"), has_ext(e, next, "VK_KHR_8bit_storage"),
	       has_ext(e, next, "VK_KHR_16bit_storage"), has_ext(e, next, "VK_KHR_shader_integer_dot_product"));
	free(e);

	uint32_t nq = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(c->pd, &nq, NULL);
	VkQueueFamilyProperties *qp = calloc(nq, sizeof *qp);
	vkGetPhysicalDeviceQueueFamilyProperties(c->pd, &nq, qp);
	c->qfam = UINT32_MAX;
	for (uint32_t i = 0; i < nq && c->qfam == UINT32_MAX; i++)
		if (qp[i].queueFlags & VK_QUEUE_COMPUTE_BIT)
			c->qfam = i;
	free(qp);
	if (c->qfam == UINT32_MAX) {
		printf("error: no compute queue\n");
		exit(1);
	}
	float prio = 1.0f;
	VkDeviceQueueCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = c->qfam,
				       .queueCount = 1, .pQueuePriorities = &prio };
	VkDeviceCreateInfo di = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
				  .pQueueCreateInfos = &qi };
	VKC(vkCreateDevice(c->pd, &di, NULL, &c->dev));
	vkGetDeviceQueue(c->dev, c->qfam, 0, &c->q);
	VkCommandPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = c->qfam };
	VKC(vkCreateCommandPool(c->dev, &pi, NULL, &c->pool));

	c->n = n;
	make_buffer(c, 0, (VkDeviceSize)n * 4);
	make_buffer(c, 1, (VkDeviceSize)n * 16);
	make_buffer(c, 2, (VkDeviceSize)n * 16);
	for (uint32_t i = 0; i < n * 4; i++) {
		((float *)c->map[1])[i] = (float)((i * 37 + 11) & 0xff) / 255.0f;
		((float *)c->map[2])[i] = (float)((i * 13 + 5) & 0xff) / 255.0f;
	}

	VkDescriptorSetLayoutBinding b[3];
	for (int i = 0; i < 3; i++)
		b[i] = (VkDescriptorSetLayoutBinding){ .binding = (uint32_t)i,
						       .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
						       .descriptorCount = 1,
						       .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT };
	VkDescriptorSetLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
					       .bindingCount = 3, .pBindings = b };
	VKC(vkCreateDescriptorSetLayout(c->dev, &li, NULL, &c->dsl));
	VkPushConstantRange pr = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = sizeof(struct push) };
	VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
					   .pSetLayouts = &c->dsl, .pushConstantRangeCount = 1,
					   .pPushConstantRanges = &pr };
	VKC(vkCreatePipelineLayout(c->dev, &pli, NULL, &c->pl));
	VkDescriptorPoolSize ps = { .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 3 };
	VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1,
					   .poolSizeCount = 1, .pPoolSizes = &ps };
	VKC(vkCreateDescriptorPool(c->dev, &dpi, NULL, &c->dpool));
	VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
					    .descriptorPool = c->dpool, .descriptorSetCount = 1, .pSetLayouts = &c->dsl };
	VKC(vkAllocateDescriptorSets(c->dev, &dai, &c->ds));
	VkDescriptorBufferInfo bufi[3];
	VkWriteDescriptorSet w[3];
	for (int i = 0; i < 3; i++) {
		bufi[i] = (VkDescriptorBufferInfo){ .buffer = c->buf[i], .range = VK_WHOLE_SIZE };
		w[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = c->ds,
					       .dstBinding = (uint32_t)i, .descriptorCount = 1,
					       .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
					       .pBufferInfo = &bufi[i] };
	}
	vkUpdateDescriptorSets(c->dev, 3, w, 0, NULL);
}

static void test_submit(struct ctx *c, uint32_t k, int m)
{
	VkPipeline p = make_pipeline(c, spv_busy, sizeof spv_busy);
	VkCommandBuffer *cb = calloc((size_t)m, sizeof *cb);
	VkFence *f = calloc((size_t)m, sizeof *f);
	double *sub = calloc((size_t)m, sizeof *sub);
	for (int i = 0; i < m; i++) {
		cb[i] = record(c, p, k);
		f[i] = fence(c);
	}
	run_once(c, cb[0]); /* warm-up */
	double one[5];
	for (int r = 0; r < 5; r++)
		one[r] = run_once(c, cb[0]);
	double gpu = median(one, 5);

	/* m submits back to back, one command buffer each */
	double t0 = now_us();
	for (int i = 0; i < m; i++) {
		VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
				    .pCommandBuffers = &cb[i] };
		double a = now_us();
		VKC(vkQueueSubmit(c->q, 1, &si, f[i]));
		sub[i] = now_us() - a;
	}
	double queued = now_us() - t0;
	VKC(vkWaitForFences(c->dev, (uint32_t)m, f, VK_TRUE, UINT64_MAX));
	double total = now_us() - t0;
	printf("result: submit one dispatch submit+wait %.1f us (k=%u, %u invocations)\n", gpu, k, c->n);
	printf("result: submit %d separate submits: vkQueueSubmit us =", m);
	for (int i = 0; i < m; i++)
		printf(" %.1f", sub[i]);
	printf("\nresult: submit %d separate submits: %.1f us in the submit calls, %.1f us until all done\n", m, queued,
	       total);

	/* the same m command buffers in one submit */
	VKC(vkResetFences(c->dev, 1, &f[0]));
	VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = (uint32_t)m,
			    .pCommandBuffers = cb };
	t0 = now_us();
	VKC(vkQueueSubmit(c->q, 1, &si, f[0]));
	double call = now_us() - t0;
	VKC(vkWaitForFences(c->dev, 1, &f[0], VK_TRUE, UINT64_MAX));
	printf("result: submit one submit of %d command buffers: %.1f us in the call, %.1f us until done\n", m, call,
	       now_us() - t0);
	printf("note: submit: a driver that waits for the previous submit shows each call after the first near the one-dispatch time\n");
	for (int i = 0; i < m; i++)
		vkDestroyFence(c->dev, f[i], NULL);
	vkFreeCommandBuffers(c->dev, c->pool, (uint32_t)m, cb);
	vkDestroyPipeline(c->dev, p, NULL);
	free(cb);
	free(f);
	free(sub);
}

static void test_dot(struct ctx *c, uint32_t k)
{
	struct { const char *name; const uint32_t *code; size_t bytes; } v[] = {
		{ "fp32", spv_dot_fp32, sizeof spv_dot_fp32 },
		{ "u8packed", spv_dot_u8, sizeof spv_dot_u8 },
	};
	for (int i = 0; i < 2; i++) {
		VkPipeline p = make_pipeline(c, v[i].code, v[i].bytes);
		VkCommandBuffer cb[2] = { record(c, p, k), record(c, p, k * 2) };
		run_once(c, cb[0]);
		double t[2][5];
		for (int r = 0; r < 5; r++)
			for (int kk = 0; kk < 2; kk++)
				t[kk][r] = run_once(c, cb[kk]);
		double t1 = median(t[0], 5), t2 = median(t[1], 5);
		double it = (t2 - t1) * 1e3 / ((double)c->n * k);
		printf("result: dot %-9s %.4f ns per invocation per iteration = %.4f ns/element (one dispatch at k: %.1f us; pixel0 %08x)\n",
		       v[i].name, it, it / 4.0, t1, ((uint32_t *)c->map[0])[0]);
		vkFreeCommandBuffers(c->dev, c->pool, 2, cb);
		vkDestroyPipeline(c->dev, p, NULL);
	}
	printf("note: dot: an iteration is the step of the inputs and the dot; the slope between k=%u and %u cancels the dispatch cost\n",
	       k, k * 2);
}

int main(int argc, char **argv)
{
	const char *tests = "submit,dot";
	int devi = 0, m = 8;
	uint32_t n = 65536, k = 256;
	for (int i = 1; i + 1 < argc; i += 2) {
		if (!strcmp(argv[i], "-t"))
			tests = argv[i + 1];
		else if (!strcmp(argv[i], "-d"))
			devi = atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "-n"))
			n = (uint32_t)atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "-k"))
			k = (uint32_t)atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "-m"))
			m = atoi(argv[i + 1]);
		else {
			printf("usage: vk_probe [-t submit,dot] [-d DEVICE] [-n INVOCATIONS] [-k K] [-m SUBMITS]\n");
			return 2;
		}
	}
	if (m < 1)
		m = 1;
	struct ctx c = { 0 };
	init(&c, devi, n);
	printf("info: n=%u k=%u m=%d\n", n, k, m);
	if (strstr(tests, "submit"))
		test_submit(&c, k, m);
	if (strstr(tests, "dot"))
		test_dot(&c, k);
	vkDeviceWaitIdle(c.dev);
	printf("done\n");
	return 0;
}
