#include "depch.h"
#include "VulkanGraphicsContext.h"
#include "VulkanCommon.h"

#include <GLFW/glfw3.h>

#include <iostream>

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

namespace Dingo
{

	namespace Utils
	{

		static std::vector<const char*> stringSetToVector(const std::unordered_set<std::string>& set)
		{
			std::vector<const char*> ret;
			for (const auto& s : set)
			{
				ret.push_back(s.c_str());
			}

			return ret;
		}

	}

	static constexpr const char* k_ValidationLayer = "VK_LAYER_KHRONOS_validation";
	// vulkan_beta.h names it, and that header needs VK_ENABLE_BETA_EXTENSIONS everywhere.
	static constexpr const char* k_PortabilitySubset = "VK_KHR_portability_subset";

	static VKAPI_ATTR VkBool32 VKAPI_CALL vulkanDebugCallback(
			VkDebugUtilsMessageSeverityFlagBitsEXT severity,
			VkDebugUtilsMessageTypeFlagsEXT types,
			const VkDebugUtilsMessengerCallbackDataEXT* data,
			void* userData)
	{
		const char* id = data->pMessageIdName ? data->pMessageIdName : "";
		const char* message = data->pMessage ? data->pMessage : "";
		const char* kind = (types & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT) ? "Validation"
			: (types & VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT) ? "Performance" : "General";

		if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
			DE_CORE_ERROR("[Vulkan] {} Error: [ {} ] {}", kind, id, message);
		else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
			DE_CORE_WARN("[Vulkan] {} Warning: [ {} ] {}", kind, id, message);
		else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT)
			DE_CORE_INFO("[Vulkan] {}: [ {} ] {}", kind, id, message);
		else
			DE_CORE_TRACE("[Vulkan] {}: [ {} ] {}", kind, id, message);

		return VK_FALSE;
	}

	VulkanGraphicsContext::VulkanGraphicsContext(const GraphicsParams& params)
		: NvrhiGraphicsContext(params)
	{}

	void VulkanGraphicsContext::Initialize()
	{
		DE_CORE_ASSERT(glfwVulkanSupported(), "GLFW reports that Vulkan is not supported. Perhaps missing a call to glfwInit()?");

		// add any extensions required by GLFW
		uint32_t glfwExtCount;
		const char** glfwExt = glfwGetRequiredInstanceExtensions(&glfwExtCount);

		for (uint32_t i = 0; i < glfwExtCount; i++)
		{
			enabledExtensions.instance.insert(std::string(glfwExt[i]));
		}

		const bool instanceCreated = CreateInstance();
		DE_CORE_VERIFY(instanceCreated, "Failed to create a Vulkan instance. See the log for the missing extensions or layers.");
		if (!instanceCreated)
		{
			return;
		}

#ifdef DE_DISTRIBUTION
		constexpr bool k_Distribution = true;
#else
		constexpr bool k_Distribution = false;
#endif
		// Without a messenger the layer prints to stdout, which a Distribution build never shows.
		if (enabledExtensions.instance.contains(VK_EXT_DEBUG_UTILS_EXTENSION_NAME) && (!k_Distribution || WantsValidation()))
		{
			CreateDebugMessenger();
		}

		// Create a throwaway surface for the application's main window so device selection can
		// verify which GPU/queue can actually present to the display the window lives on (the
		// multi-GPU / hybrid-graphics case). The swap chain creates its own surface later; this
		// one only informs selection and is destroyed immediately afterwards.
		vk::SurfaceKHR probeSurface = nullptr;
		if (m_Window)
		{
			const VkResult surfaceResult = glfwCreateWindowSurface(m_VulkanInstance, m_Window, nullptr, (VkSurfaceKHR*)&probeSurface);
			if (surfaceResult != VK_SUCCESS)
			{
				probeSurface = nullptr;
				DE_CORE_WARN("Failed to create a probe surface for device selection (error {}); falling back to surface-independent present detection.", std::string(nvrhi::vulkan::resultToString(surfaceResult)));
			}
		}

		const bool devicePicked = PickPhysicalDevice(probeSurface);

		if (probeSurface)
		{
			m_VulkanInstance.destroySurfaceKHR(probeSurface);
		}

		DE_CORE_VERIFY(devicePicked, "Failed to find a suitable Vulkan device that can present to the application window.");
		if (!devicePicked)
		{
			// DE_CORE_VERIFY logs + debug-breaks but does not return (and is a no-op if verifies are
			// compiled out), so stop here explicitly. Continuing would run CreateDevice() and the swap
			// chain with default queue indices (Graphics/Present == -1 -> 0xFFFFFFFF queue families).
			return;
		}

		CreateDevice();
		CreateDeviceHandle();
		QuerySupportedSampleCounts();
	}

	void VulkanGraphicsContext::Shutdown()
	{
		m_RendererString.clear();

		if (m_DeviceHandle)
		{
			m_DeviceHandle->waitForIdle();
			m_DeviceHandle->runGarbageCollection();
			m_DeviceHandle = nullptr;
		}
		m_NvrhiDevice = nullptr;

		if (m_VulkanDevice)
		{
			m_VulkanDevice.destroy();
			m_VulkanDevice = nullptr;
		}

		if (m_DebugMessenger)
		{
			m_VulkanInstance.destroyDebugUtilsMessengerEXT(m_DebugMessenger);
			m_DebugMessenger = nullptr;
		}

		if (m_VulkanInstance)
		{
			m_VulkanInstance.destroy();
			m_VulkanInstance = nullptr;
		}
	}

	bool VulkanGraphicsContext::WantsValidation() const
	{
#ifdef DE_DEBUG
		return m_Params.VulkanValidation.value_or(true);
#else
		return m_Params.VulkanValidation.value_or(false);
#endif
	}

	bool VulkanGraphicsContext::CreateInstance()
	{
		if (WantsValidation())
			optionalExtensions.layers.insert(k_ValidationLayer);
#ifdef DE_PLATFORM_MACOS
		// Without it the loader hides portability drivers such as MoltenVK, macOS's only one. Not asked
		// for elsewhere, where it would also offer layered drivers (Mesa's Dozen on D3D12) to device selection.
		optionalExtensions.instance.insert(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
#endif

		//PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = m_DynamicLoader->getProcAddress<PFN_vkGetInstanceProcAddr>("vkGetInstanceProcAddr");
		PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = m_DynamicLoader.getProcAddress<PFN_vkGetInstanceProcAddr>("vkGetInstanceProcAddr");
		VULKAN_HPP_DEFAULT_DISPATCHER.init(vkGetInstanceProcAddr);

		std::unordered_set<std::string> requiredExtensions = enabledExtensions.instance;

		// figure out which optional extensions are supported
		for (const auto& instanceExt : vk::enumerateInstanceExtensionProperties())
		{
			const std::string name = instanceExt.extensionName;
			if (optionalExtensions.instance.find(name) != optionalExtensions.instance.end())
			{
				enabledExtensions.instance.insert(name);
			}

			requiredExtensions.erase(name);
		}

		if (!requiredExtensions.empty())
		{
			std::stringstream ss;
			ss << "Cannot create a Vulkan instance because the following required extension(s) are not supported (is a Vulkan driver installed?):";
			for (const auto& ext : requiredExtensions)
			{
				ss << std::endl << "  - " << ext;
			}

			DE_CORE_ERROR("{}", ss.str());
			return false;
		}

		DE_CORE_TRACE("Enabled Vulkan instance extensions ({}):", enabledExtensions.instance.size());
		for (const auto& ext : enabledExtensions.instance)
		{
			DE_CORE_TRACE("    {}", ext.c_str());
		}

		std::unordered_set<std::string> requiredLayers = enabledExtensions.layers;

		for (const auto& layer : vk::enumerateInstanceLayerProperties())
		{
			const std::string name = layer.layerName;
			if (optionalExtensions.layers.find(name) != optionalExtensions.layers.end())
			{
				enabledExtensions.layers.insert(name);
			}

			requiredLayers.erase(name);
		}

		if (!requiredLayers.empty())
		{
			std::stringstream ss;
			ss << "Cannot create a Vulkan instance because the following required layer(s) are not supported:";
			for (const auto& ext : requiredLayers)
			{
				ss << std::endl << "  - " << ext;
			}

			DE_CORE_ERROR("{}", ss.str());
			return false;
		}

		if (WantsValidation() && !enabledExtensions.layers.contains(k_ValidationLayer))
		{
			DE_CORE_WARN("The Vulkan validation layer ({}) is not installed, so Vulkan usage errors go unreported. It ships with the Vulkan SDK; on Linux, source the SDK's setup-env.sh or install the distribution's validation layers package.", k_ValidationLayer);
		}

		DE_CORE_TRACE("Enabled Vulkan Layer(s) ({}):", enabledExtensions.layers.size());
		for (const auto& layer : enabledExtensions.layers)
		{
			DE_CORE_TRACE("    {}", layer.c_str());
		}

		auto instanceExtVec = Utils::stringSetToVector(enabledExtensions.instance);
		auto layerVec = Utils::stringSetToVector(enabledExtensions.layers);

		// Query the Vulkan API version supported on the system to make sure we use at least 1.3 when that's present.
		uint32_t apiVersion = 0;
		const vk::Result res = vk::enumerateInstanceVersion(&apiVersion);
		if (res != vk::Result::eSuccess)
		{
			DE_CORE_ERROR("Call to vkEnumerateInstanceVersion failed, error code = {}", nvrhi::vulkan::resultToString(VkResult(res)));
			return false;
		}

		const uint32_t minimumVulkanVersion = VK_MAKE_API_VERSION(0, 1, 3, 0);

		// Check if the Vulkan API version is sufficient.
		if (apiVersion < minimumVulkanVersion)
		{
			DE_CORE_ERROR("The Vulkan API version supported on the system ({}.{}.{}) is too low, at least {}.{}.{} is required.",
				VK_API_VERSION_MAJOR(apiVersion), VK_API_VERSION_MINOR(apiVersion), VK_API_VERSION_PATCH(apiVersion),
				VK_API_VERSION_MAJOR(minimumVulkanVersion), VK_API_VERSION_MINOR(minimumVulkanVersion), VK_API_VERSION_PATCH(minimumVulkanVersion));
			DE_CORE_VERIFY(false);
		}

		vk::ApplicationInfo applicationInfo = vk::ApplicationInfo()
			.setPApplicationName("Hello Triangle")
			.setApplicationVersion(VK_MAKE_VERSION(1, 0, 0))
			.setPEngineName("Dingo Engine")
			.setApiVersion(VK_API_VERSION_1_3);

		vk::InstanceCreateInfo instanceCreateInfo = vk::InstanceCreateInfo()
			.setEnabledLayerCount(uint32_t(layerVec.size()))
			.setPpEnabledLayerNames(layerVec.data())
			.setEnabledExtensionCount(uint32_t(instanceExtVec.size()))
			.setPpEnabledExtensionNames(instanceExtVec.data())
			.setPApplicationInfo(&applicationInfo);

		if (enabledExtensions.instance.contains(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME))
			instanceCreateInfo.setFlags(vk::InstanceCreateFlagBits::eEnumeratePortabilityKHR);

		vk::Result result = vk::createInstance(&instanceCreateInfo, nullptr, &m_VulkanInstance);

		// A manifest can list the layer while its library fails to load (Homebrew's names it without a
		// path, which dyld doesn't search): the layer is optional, so run without it.
		if (result == vk::Result::eErrorLayerNotPresent && enabledExtensions.layers.erase(k_ValidationLayer) > 0)
		{
#ifdef DE_PLATFORM_MACOS
			DE_CORE_WARN("The Vulkan validation layer is listed but failed to load, so Vulkan usage errors go unreported. Source build/macos-env.sh (from Generate-macOS.sh) first.");
#else
			DE_CORE_WARN("The Vulkan validation layer is listed but failed to load, so Vulkan usage errors go unreported.");
#endif
			layerVec = Utils::stringSetToVector(enabledExtensions.layers);
			instanceCreateInfo.setEnabledLayerCount(uint32_t(layerVec.size())).setPpEnabledLayerNames(layerVec.data());
			result = vk::createInstance(&instanceCreateInfo, nullptr, &m_VulkanInstance);
		}

		if (result != vk::Result::eSuccess)
		{
			DE_CORE_ERROR("vkCreateInstance failed, error code = {}", nvrhi::vulkan::resultToString(VkResult(result)));
			return false;
		}

		VULKAN_HPP_DEFAULT_DISPATCHER.init(m_VulkanInstance);
		return true;
	}

	void VulkanGraphicsContext::CreateDebugMessenger()
	{
		const vk::DebugUtilsMessengerCreateInfoEXT createInfo = vk::DebugUtilsMessengerCreateInfoEXT()
			.setMessageSeverity(vk::DebugUtilsMessageSeverityFlagBitsEXT::eError |
								vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning |
								vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo)
			.setMessageType(vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral |
							vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation |
							vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance)
			.setPfnUserCallback(reinterpret_cast<vk::PFN_DebugUtilsMessengerCallbackEXT>(vulkanDebugCallback));

		const vk::Result result = m_VulkanInstance.createDebugUtilsMessengerEXT(&createInfo, nullptr, &m_DebugMessenger);
		DE_CORE_ASSERT(result == vk::Result::eSuccess, "Failed to create the Vulkan debug messenger.");
	}

	bool VulkanGraphicsContext::PickPhysicalDevice(vk::SurfaceKHR surface)
	{
		const std::vector<vk::PhysicalDevice> physicalDevices = m_VulkanInstance.enumeratePhysicalDevices();

		// Start building an error message in case we cannot find a device.
		std::stringstream errorStream;
		errorStream << "Cannot find a Vulkan device that supports all the required extensions and properties.";

		struct Candidate
		{
			vk::PhysicalDevice device;
			QueueFamilyIndices indices;
		};

		// Presentable candidates split by GPU type: prefer a discrete GPU, but fall back to an
		// integrated/other GPU that can actually present to this window's display (the hybrid
		// laptop case where the dGPU does not drive the panel the window is on).
		std::vector<Candidate> discretePresentable;
		std::vector<Candidate> otherPresentable;
		bool haveUsableButNonPresentable = false;

		for (const vk::PhysicalDevice& dev : physicalDevices)
		{
			const vk::PhysicalDeviceProperties prop = dev.getProperties();

			errorStream << std::endl << prop.deviceName.data() << ":";

			// check that all required device extensions are present
			std::unordered_set<std::string> requiredExtensions = enabledExtensions.device;
			for (const auto& ext : dev.enumerateDeviceExtensionProperties())
			{
				requiredExtensions.erase(std::string(ext.extensionName.data()));
			}

			bool deviceIsGood = true;

			if (!requiredExtensions.empty())
			{
				// device is missing one or more required extensions
				for (const auto& ext : requiredExtensions)
				{
					errorStream << std::endl << "  - missing " << ext;
				}
				deviceIsGood = false;
			}

			const vk::PhysicalDeviceFeatures deviceFeatures = dev.getFeatures();
			if (!deviceFeatures.samplerAnisotropy)
			{
				// device is a toaster oven
				errorStream << std::endl << "  - does not support samplerAnisotropy";
				deviceIsGood = false;
			}
			if (!deviceFeatures.textureCompressionBC)
			{
				errorStream << std::endl << "  - does not support textureCompressionBC";
				deviceIsGood = false;
			}

			// Fresh per-device queue families -- never reuse indices across devices.
			QueueFamilyIndices indices;
			if (!FindQueueFamilies(dev, surface, indices))
			{
				errorStream << std::endl << "  - does not provide a graphics queue";
				deviceIsGood = false;
			}

			if (!deviceIsGood)
				continue;

			if (indices.Present == -1)
			{
				// Usable for rendering, but cannot present to the window's surface (likely a GPU
				// that does not drive the display the window is on). Remember it only so we can
				// emit a clear diagnostic if nothing can present.
				errorStream << std::endl << "  - cannot present to the application window's surface";
				haveUsableButNonPresentable = true;
				continue;
			}

			if (prop.deviceType == vk::PhysicalDeviceType::eDiscreteGpu)
				discretePresentable.push_back({ dev, indices });
			else
				otherPresentable.push_back({ dev, indices });
		}

		const Candidate* chosen = nullptr;
		const char* reason = nullptr;
		if (!discretePresentable.empty())
		{
			chosen = &discretePresentable.front();
			reason = "discrete GPU, can present to the window";
		}
		else if (!otherPresentable.empty())
		{
			chosen = &otherPresentable.front();
			reason = "integrated/other GPU, can present to the window";
		}

		if (!chosen)
		{
			if (haveUsableButNonPresentable)
			{
				DE_CORE_ERROR("Found a usable Vulkan GPU, but none can present to the application window's surface. "
					"This is the multi-GPU / hybrid-graphics case where the window is on a display driven by a different "
					"adapter. Move the window to the primary display or update GPU drivers.\n{}", errorStream.str().c_str());
			}
			else
			{
				DE_CORE_ERROR("{}", errorStream.str().c_str());
			}
			return false;
		}

		m_VulkanPhysicalDevice = chosen->device;
		m_QueueFamilyIndices = chosen->indices;
		DE_CORE_TRACE("Selected Vulkan physical device: {} ({})", std::string(chosen->device.getProperties().deviceName.data()), reason);
		return true;
	}

	bool VulkanGraphicsContext::FindQueueFamilies(vk::PhysicalDevice physicalDevice, vk::SurfaceKHR surface, QueueFamilyIndices& outIndices) const
	{
		outIndices = QueueFamilyIndices{};

		const std::vector<vk::QueueFamilyProperties> props = physicalDevice.getQueueFamilyProperties();

		int32_t dedicatedTransfer = -1;

		for (int i = 0; i < int(props.size()); i++)
		{
			const vk::QueueFamilyProperties& queueFamily = props[i];
			if (queueFamily.queueCount == 0)
				continue;

			if (outIndices.Graphics == -1 && (queueFamily.queueFlags & vk::QueueFlagBits::eGraphics))
			{
				outIndices.Graphics = i;
			}

			if (outIndices.Compute == -1 &&
				(queueFamily.queueFlags & vk::QueueFlagBits::eCompute) &&
				!(queueFamily.queueFlags & vk::QueueFlagBits::eGraphics))
			{
				outIndices.Compute = i;
			}

			if (dedicatedTransfer == -1 &&
				(queueFamily.queueFlags & vk::QueueFlagBits::eTransfer) &&
				!(queueFamily.queueFlags & vk::QueueFlagBits::eCompute) &&
				!(queueFamily.queueFlags & vk::QueueFlagBits::eGraphics))
			{
				dedicatedTransfer = i;
			}

			if (outIndices.Present == -1)
			{
				// Prefer a true per-surface check so we only accept a queue that can present to
				// THIS window's display. Fall back to the surface-independent GLFW query only when
				// no surface is available (e.g. probe-surface creation failed).
				bool presentSupported = false;
				if (surface)
				{
					presentSupported = physicalDevice.getSurfaceSupportKHR(uint32_t(i), surface) == VK_TRUE;
				}
				else
				{
					presentSupported = glfwGetPhysicalDevicePresentationSupport(m_VulkanInstance, physicalDevice, i) != 0;
				}

				if (presentSupported)
				{
					outIndices.Present = i;
				}
			}
		}

		// Use a dedicated transfer-only family when one exists (better copy/DMA overlap); otherwise
		// fall back to the graphics family. Integrated GPUs frequently expose no transfer-only
		// family, so requiring one here would wrongly reject the very GPU that drives the panel.
		outIndices.Transfer = (dedicatedTransfer != -1) ? dedicatedTransfer : outIndices.Graphics;

		// A device is usable if it can render. Present capability is reported separately via
		// outIndices.Present (may be -1) so the caller can prefer present-capable GPUs.
		return outIndices.Graphics != -1;
	}

	void VulkanGraphicsContext::CreateDevice()
	{
		const vk::PhysicalDeviceProperties physicalDeviceProperties = m_VulkanPhysicalDevice.getProperties();
		m_RendererString = std::string(physicalDeviceProperties.deviceName.data());

		m_AdapterInfo.Name = m_RendererString;
		m_AdapterInfo.VendorID = physicalDeviceProperties.vendorID;
		m_AdapterInfo.DeviceID = physicalDeviceProperties.deviceID;
		switch (physicalDeviceProperties.deviceType)
		{
			case vk::PhysicalDeviceType::eDiscreteGpu:   m_AdapterInfo.DeviceType = AdapterDeviceType::Discrete;   break;
			case vk::PhysicalDeviceType::eIntegratedGpu: m_AdapterInfo.DeviceType = AdapterDeviceType::Integrated; break;
			case vk::PhysicalDeviceType::eVirtualGpu:    m_AdapterInfo.DeviceType = AdapterDeviceType::Virtual;    break;
			case vk::PhysicalDeviceType::eCpu:           m_AdapterInfo.DeviceType = AdapterDeviceType::Software;   break;
			default:                                     m_AdapterInfo.DeviceType = AdapterDeviceType::Unknown;    break;
		}
		auto memProps = m_VulkanPhysicalDevice.getMemoryProperties();
		for (uint32_t i = 0; i < memProps.memoryHeapCount; ++i)
		{
			if (memProps.memoryHeaps[i].flags & vk::MemoryHeapFlagBits::eDeviceLocal)
				m_AdapterInfo.DedicatedVideoMemory += memProps.memoryHeaps[i].size;
		}

		vk::PhysicalDeviceBufferDeviceAddressFeatures bufferDeviceAddressFeatures = vk::PhysicalDeviceBufferDeviceAddressFeatures();

		std::unordered_set<int> uniqueQueueFamilies = {
			m_QueueFamilyIndices.Graphics,
			m_QueueFamilyIndices.Transfer
		};
		if (m_QueueFamilyIndices.Present != -1)
		{
			uniqueQueueFamilies.insert(m_QueueFamilyIndices.Present);
		}

		//if (!m_DeviceParams.headlessDevice)
		//	uniqueQueueFamilies.insert(m_QueueFamilyIndices.Present);

		//if (m_DeviceParams.enableComputeQueue)
		//	uniqueQueueFamilies.insert(m_QueueFamilyIndices.Compute);

		//if (m_DeviceParams.enableCopyQueue)
		//	uniqueQueueFamilies.insert(m_QueueFamilyIndices.Transfer);

		float priority = 1.f;
		std::vector<vk::DeviceQueueCreateInfo> queueDesc;
		queueDesc.reserve(uniqueQueueFamilies.size());
		for (int queueFamily : uniqueQueueFamilies)
		{
			queueDesc.push_back(vk::DeviceQueueCreateInfo()
									.setQueueFamilyIndex(queueFamily)
									.setQueueCount(1)
									.setPQueuePriorities(&priority));
		}

		const vk::PhysicalDeviceFeatures supported = m_VulkanPhysicalDevice.getFeatures();
		m_SupportsWireframe = supported.fillModeNonSolid == VK_TRUE;
		m_SupportsClipDistance = supported.shaderClipDistance == VK_TRUE;

		// Engine shaders use no geometry or tessellation stage; a device without them (MoltenVK has no
		// geometry shaders) still runs everything but a user shader that needs one.
		if (!supported.geometryShader)
			DE_CORE_INFO("This Vulkan device has no geometry shaders; a shader with a geometry stage will fail to load.");
		if (!supported.tessellationShader)
			DE_CORE_INFO("This Vulkan device has no tessellation shaders; a shader with a tessellation stage will fail to load.");

		vk::PhysicalDeviceFeatures deviceFeatures = vk::PhysicalDeviceFeatures()
			.setShaderImageGatherExtended(supported.shaderImageGatherExtended)
			.setSamplerAnisotropy(true)
			.setTessellationShader(supported.tessellationShader)
			.setTextureCompressionBC(true)
			.setGeometryShader(supported.geometryShader)
			.setImageCubeArray(supported.imageCubeArray)
			.setDualSrcBlend(supported.dualSrcBlend)
			.setFillModeNonSolid(m_SupportsWireframe)
			.setShaderClipDistance(m_SupportsClipDistance)
			.setShaderStorageImageExtendedFormats(supported.shaderStorageImageExtendedFormats);

		vk::PhysicalDeviceVulkan13Features vulkan13features = vk::PhysicalDeviceVulkan13Features()
			.setShaderDemoteToHelperInvocation(true);

		vk::PhysicalDeviceVulkan12Features vulkan12features = vk::PhysicalDeviceVulkan12Features()
			.setDescriptorIndexing(true)
			.setRuntimeDescriptorArray(true)
			.setDescriptorBindingPartiallyBound(true)
			.setDescriptorBindingVariableDescriptorCount(true)
			.setTimelineSemaphore(true)
			.setShaderSampledImageArrayNonUniformIndexing(true)
			.setBufferDeviceAddress(bufferDeviceAddressFeatures.bufferDeviceAddress)
			.setPNext(&vulkan13features);

		// Enabled on its own rather than through optionalExtensions.device, which is never enabled.
		m_SwapChainColorSpaceSupported = enabledExtensions.instance.contains(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
		for (const vk::ExtensionProperties& ext : m_VulkanPhysicalDevice.enumerateDeviceExtensionProperties())
		{
			if (std::string_view(ext.extensionName.data()) == VK_EXT_HDR_METADATA_EXTENSION_NAME)
			{
				enabledExtensions.device.insert(VK_EXT_HDR_METADATA_EXTENSION_NAME);
				m_HdrMetadataSupported = true;
			}
			// A device that lists it must have it enabled (VUID-VkDeviceCreateInfo-pProperties-04451).
			else if (std::string_view(ext.extensionName.data()) == k_PortabilitySubset)
			{
				enabledExtensions.device.insert(k_PortabilitySubset);
			}
		}

		auto layerVec = Utils::stringSetToVector(enabledExtensions.layers);
		auto extVec = Utils::stringSetToVector(enabledExtensions.device);

		vk::DeviceCreateInfo deviceCreateInfo = vk::DeviceCreateInfo()
			.setPQueueCreateInfos(queueDesc.data())
			.setQueueCreateInfoCount(uint32_t(queueDesc.size()))
			.setPEnabledFeatures(&deviceFeatures)
			.setEnabledExtensionCount(uint32_t(extVec.size()))
			.setPpEnabledExtensionNames(extVec.data())
			.setEnabledLayerCount(uint32_t(layerVec.size()))
			.setPpEnabledLayerNames(layerVec.data())
			.setPNext(&vulkan12features);

		const vk::Result result = m_VulkanPhysicalDevice.createDevice(&deviceCreateInfo, nullptr, &m_VulkanDevice);
		DE_CORE_ASSERT(result == vk::Result::eSuccess, "Failed to create Vulkan device.");

		m_VulkanDevice.getQueue(m_QueueFamilyIndices.Graphics, 0, &m_GraphicsQueue);
		m_VulkanDevice.getQueue(m_QueueFamilyIndices.Transfer, 0, &m_TransferQueue);
		if (m_QueueFamilyIndices.Present != -1)
		{
			m_VulkanDevice.getQueue(m_QueueFamilyIndices.Present, 0, &m_PresentQueue);
		}

		VULKAN_HPP_DEFAULT_DISPATCHER.init(m_VulkanDevice);

		DE_CORE_TRACE("Created Vulkan device: {}", m_RendererString);
	}

	void VulkanGraphicsContext::QuerySupportedSampleCounts()
	{
		const vk::ImageUsageFlags colorUsage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled
			| vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst;
		const vk::ImageUsageFlags depthUsage = vk::ImageUsageFlagBits::eDepthStencilAttachment | vk::ImageUsageFlagBits::eSampled
			| vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst;
		// A sampleable depth is typeless, which NVRHI creates mutable and extended-usage.
		const vk::ImageCreateFlags depthFlags = vk::ImageCreateFlagBits::eMutableFormat | vk::ImageCreateFlagBits::eExtendedUsage;

		const vk::PhysicalDeviceLimits limits = m_VulkanPhysicalDevice.getProperties().limits;
		const VkSampleCountFlags colorLimit = static_cast<VkSampleCountFlags>(limits.framebufferColorSampleCounts & limits.sampledImageColorSampleCounts);
		const VkSampleCountFlags depthLimit = static_cast<VkSampleCountFlags>(limits.framebufferDepthSampleCounts & limits.sampledImageDepthSampleCounts);

		const auto formatCounts = [this](vk::Format format, vk::ImageUsageFlags usage, vk::ImageCreateFlags flags) -> VkSampleCountFlags
		{
			try
			{
				return static_cast<VkSampleCountFlags>(m_VulkanPhysicalDevice.getImageFormatProperties(format, vk::ImageType::e2D, vk::ImageTiling::eOptimal, usage, flags).sampleCounts);
			}
			catch (const vk::SystemError&)
			{
				return 1u;
			}
		};

		struct ColorFormat { TextureFormat Format; vk::Format Vulkan; };
		const ColorFormat colorFormats[] = {
			{ TextureFormat::RGBA8_UNORM, vk::Format::eR8G8B8A8Unorm }, { TextureFormat::RGBA32F, vk::Format::eR32G32B32A32Sfloat },
			{ TextureFormat::RGBA16F, vk::Format::eR16G16B16A16Sfloat }, { TextureFormat::R11G11B10F, vk::Format::eB10G11R11UfloatPack32 },
			{ TextureFormat::R8, vk::Format::eR8Unorm }, { TextureFormat::R16F, vk::Format::eR16Sfloat }, { TextureFormat::R32F, vk::Format::eR32Sfloat },
		};

		FormatSampleCounts counts = {};
		for (const ColorFormat& color : colorFormats)
			counts[static_cast<size_t>(color.Format)] = colorLimit & formatCounts(color.Vulkan, colorUsage, {});
		counts[static_cast<size_t>(TextureFormat::D32)] = depthLimit & formatCounts(vk::Format::eD32Sfloat, depthUsage, depthFlags);

		SetSupportedSampleCounts(counts, "Vulkan");
	}

	void VulkanGraphicsContext::CreateDeviceHandle()
	{
		auto vecInstanceExt = Utils::stringSetToVector(enabledExtensions.instance);
		auto vecLayers = Utils::stringSetToVector(enabledExtensions.layers);
		auto vecDeviceExt = Utils::stringSetToVector(enabledExtensions.device);

		// Value-initialize: the queue handles (graphicsQueue/transferQueue/computeQueue) are raw
		// VkQueue with no default initializer in NVRHI's DeviceDesc. NVRHI treats a null queue as
		// "unused" (if (desc.transferQueue) ...), so any queue we don't set below must read as null
		// rather than indeterminate stack garbage -- e.g. transferQueue on GPUs without a dedicated
		// transfer family, and computeQueue which this context never sets.
		nvrhi::vulkan::DeviceDesc deviceDesc{};
		deviceDesc.errorCB = &NvrhiMessageCallback::Get();
		deviceDesc.instance = m_VulkanInstance;
		deviceDesc.physicalDevice = m_VulkanPhysicalDevice;
		deviceDesc.device = m_VulkanDevice;
		deviceDesc.graphicsQueue = m_GraphicsQueue;
		deviceDesc.graphicsQueueIndex = m_QueueFamilyIndices.Graphics;
		//if (m_DeviceParams.enableComputeQueue)
		//{
		//	deviceDesc.computeQueue = m_ComputeQueue;
		//	deviceDesc.computeQueueIndex = m_QueueFamilyIndices.Compute;
		//}
		// Only register a separate transfer queue with NVRHI when the device actually has a
		// dedicated transfer family. When Transfer fell back to the graphics family (common on
		// integrated GPUs), handing NVRHI the graphics queue as a distinct transfer queue is wrong.
		const bool hasDedicatedTransferQueue = m_QueueFamilyIndices.Transfer != -1 && m_QueueFamilyIndices.Transfer != m_QueueFamilyIndices.Graphics;
		if (hasDedicatedTransferQueue)
		{
			deviceDesc.transferQueue = m_TransferQueue;
			deviceDesc.transferQueueIndex = m_QueueFamilyIndices.Transfer;
		}
		deviceDesc.instanceExtensions = vecInstanceExt.data();
		deviceDesc.numInstanceExtensions = vecInstanceExt.size();
		deviceDesc.deviceExtensions = vecDeviceExt.data();
		deviceDesc.numDeviceExtensions = vecDeviceExt.size();
		deviceDesc.bufferDeviceAddressSupported = m_BufferDeviceAddressSupported;

		m_DeviceHandle = m_NvrhiDevice = nvrhi::vulkan::createDevice(deviceDesc);

		DE_CORE_ASSERT(m_DeviceHandle != nullptr);
		DE_CORE_ASSERT(m_NvrhiDevice != nullptr);
	}

}
