// Makes a compute pipeline of a shader as lib/vulkan does and prints the driver's statistics. For isa.sh.
// usage: pipeline FILE.spv THREADS SHARED_WORDS
#include <vulkan/vulkan.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

#define CHECK(x) if (VkResult r = (x); r != VK_SUCCESS) { std::fprintf(stderr, #x ": %d\n", r); return 1; }

int main(int argc, char **argv) {
  if (argc != 4) { std::fprintf(stderr, "usage: pipeline FILE.spv THREADS SHARED_WORDS\n"); return 2; }
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ic{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ic.pApplicationInfo = &app;
  VkInstance instance;
  CHECK(vkCreateInstance(&ic, nullptr, &instance));
  uint32_t n = 1;
  VkPhysicalDevice phys = VK_NULL_HANDLE;
  vkEnumeratePhysicalDevices(instance, &n, &phys);
  if (!phys) { std::fprintf(stderr, "no device\n"); return 1; }
  VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR fe{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
  VkPhysicalDeviceVulkan13Features f3{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &fe};
  VkPhysicalDeviceVulkan12Features f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f3};
  VkPhysicalDeviceVulkan11Features f1{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f2};
  VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f1};
  vkGetPhysicalDeviceFeatures2(phys, &f);
  f.features.robustBufferAccess = VK_FALSE;
  const float priority = 1;
  VkDeviceQueueCreateInfo qc{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qc.queueCount = 1;
  qc.pQueuePriorities = &priority;
  const char *extensions[] = {"VK_KHR_pipeline_executable_properties", "VK_KHR_shader_maximal_reconvergence"};
  VkDeviceCreateInfo dc{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f};
  dc.queueCreateInfoCount = 1;
  dc.pQueueCreateInfos = &qc;
  dc.enabledExtensionCount = 2;
  dc.ppEnabledExtensionNames = extensions;
  VkDevice dev;
  CHECK(vkCreateDevice(phys, &dc, nullptr, &dev));
  VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, 256};
  VkPipelineLayoutCreateInfo lc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  lc.pushConstantRangeCount = 1;
  lc.pPushConstantRanges = &range;
  VkPipelineLayout layout;
  CHECK(vkCreatePipelineLayout(dev, &lc, nullptr, &layout));

  std::ifstream file(argv[1], std::ios::binary);
  const std::vector<char> code((std::istreambuf_iterator<char>(file)), {});
  VkShaderModuleCreateInfo mc{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, code.size(), reinterpret_cast<const uint32_t *>(code.data())};
  VkShaderModule module;
  CHECK(vkCreateShaderModule(dev, &mc, nullptr, &module));
  const uint32_t values[] = {static_cast<uint32_t>(std::atoi(argv[2])), static_cast<uint32_t>(std::atoi(argv[3]))};
  const VkSpecializationMapEntry entries[] = {{0, 0, 4}, {3, 4, 4}};   // the threads of a block, the words of shared memory
  const VkSpecializationInfo si{2, entries, sizeof values, values};
  const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo warp{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, nullptr, 32};
  VkComputePipelineCreateInfo pc{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
  pc.flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
  pc.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, &warp, VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT,
              VK_SHADER_STAGE_COMPUTE_BIT, module, "main", &si};
  pc.layout = layout;
  VkPipeline pipeline;
  CHECK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &pc, nullptr, &pipeline));
  const auto statistics = reinterpret_cast<PFN_vkGetPipelineExecutableStatisticsKHR>(vkGetDeviceProcAddr(dev, "vkGetPipelineExecutableStatisticsKHR"));
  const VkPipelineExecutableInfoKHR info{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, nullptr, pipeline, 0};
  uint32_t count = 0;
  statistics(dev, &info, &count, nullptr);
  std::vector<VkPipelineExecutableStatisticKHR> all(count, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
  statistics(dev, &info, &count, all.data());
  for (const auto &s : all)
    for (const char *name : {"VGPRs", "Spilled VGPRs", "Scratch size", "Subgroups per SIMD"})
      if (std::strcmp(s.name, name) == 0 && s.format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR)
        std::printf("STAT %s %llu\n", name, static_cast<unsigned long long>(s.value.u64));
  return 0;
}
