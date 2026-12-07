#include "depch.h"
#include "DingoEngine/Graphics/AutoExposureParams.h"
#include "DingoEngine/Graphics/ColourGrade.h"
#include "DingoEngine/Graphics/ComputePass.h"
#include "DingoEngine/Graphics/MaterialAccess.h"
#include "DingoEngine/Graphics/PostProcess.h"
#include "DingoEngine/Graphics/PostProcessAccess.h"
#include "DingoEngine/Graphics/Renderer.h"
#include "DingoEngine/Graphics/FullscreenPass.h"
#include "DingoEngine/Graphics/FramebufferFormat.h"
#include "DingoEngine/Graphics/DitherStep.h"
#include "DingoEngine/Graphics/FxaaPreset.h"
#include "DingoEngine/Graphics/Light.h"
#include "DingoEngine/Graphics/RendererBackend.h"
#include "DingoEngine/Graphics/SceneTargetKey.h"
#include "DingoEngine/Graphics/TextureLayout.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>

namespace Dingo
{

	namespace
	{
		// std140, mirrored by ToneMapData in PostToneMap.glsl.
		struct ToneMapData
		{
			glm::vec4 Tone{ 0.0f };  // x = operator, y = exposure multiplier, z = knee, w = white point
			glm::vec4 Bloom{ 0.0f }; // x = intensity
			glm::vec4 Output{ 0.0f }; // x = dither amplitude, 0 for none
			glm::vec4 Exposure{ 0.0f }; // x = 1 when the view's adapted exposure applies
			Internal::ColourGradeUniform Grade;
		};

		// std140, mirrored by ResolveData in PostResolve.glsl.
		struct ResolveData
		{
			glm::vec4 Params{ 1.0f, 0.0f, 0.0f, 0.0f }; // x = manual exposure multiplier, y = 1 when the view's adapted exposure applies
		};

		struct MsaaFailure
		{
			Internal::SceneTargetKind Kind;
			uint32_t Width = 0;
			uint32_t Height = 0;

			bool operator==(const MsaaFailure&) const = default;
		};

		// std140, mirrored by BloomData in PostBloom.glsl.
		struct BloomData
		{
			glm::vec4 Source{ 0.0f };    // xy = one source texel in UV, z = upsample radius
			glm::vec4 Threshold{ 0.0f }; // x = threshold, y = knee, z = 1 when it applies to the auto-exposed brightness
		};

		// std140, mirrored by AmbientOcclusionData in PostAmbientOcclusion.glsl.
		struct AmbientOcclusionData
		{
			glm::mat4 InverseProjection{ 1.0f };
			glm::vec4 Params{ 0.0f }; // x = radius, y = intensity / radius^6, z = bias, w = power
			glm::vec4 Target{ 0.0f }; // xy = one texel of the pass's target in UV, z = its pixels per unit at distance 1, w = 1 orthographic
			glm::vec4 Blur{ 0.0f };   // xy = the blur's step in UV, zw = one depth texel in UV
			glm::vec4 Fog{ 0.0f };    // the apply pass's: x = start, y = end, z = density, w = FogMode (0 = none)
			glm::vec4 FogOpacity{ 0.0f }; // x = the fog's MaxOpacity
			glm::vec4 VolumeParams{ 0.0f }; // the apply pass's froxel volume, as Renderer3D::CameraData's
			glm::vec4 VolumeGrid{ 0.0f };
		};

		constexpr uint32_t k_BloomLevels = 6;

		uint32_t BloomLevelSize(uint32_t size, uint32_t level)
		{
			return std::max(size >> (level + 1), 1u);
		}

		glm::vec4 TexelOf(const Framebuffer* framebuffer, float z = 0.0f)
		{
			return glm::vec4(1.0f / static_cast<float>(framebuffer->GetWidth()), 1.0f / static_cast<float>(framebuffer->GetHeight()), z, 0.0f);
		}

		float FiniteOr(float value, float fallback)
		{
			return std::isfinite(value) ? value : fallback;
		}

		// SetUniform spends one of the material buffer's writes for the frame, so only a change does.
		template<typename T>
		void SetUniformIfChanged(Material* material, const T& data)
		{
			const std::vector<uint8_t>& current = Internal::MaterialAccess::GetUniformCPUData(material);
			if (current.size() == sizeof(T) && std::memcmp(current.data(), &data, sizeof(T)) == 0)
				return;
			material->SetUniform(data);
		}
	}

	struct PostProcessStack::Data
	{
		// Level 0 is half the scene target's size, each next one half again (at least 1 x 1).
		struct BloomChain
		{
			std::array<Framebuffer*, k_BloomLevels> Levels = {};
			std::array<Material*, k_BloomLevels> Down = {};   // Down[0] filters the scene into level 0
			std::array<Material*, k_BloomLevels - 1> Up = {}; // Up[i] adds level i + 1 into level i
		};

		// Raw takes the samples and, after the blur's two passes (through Blurred), the result.
		struct AmbientOcclusionChain
		{
			Framebuffer* Raw = nullptr;
			Framebuffer* Blurred = nullptr;
			Material* Sample = nullptr;
			Material* BlurAcross = nullptr;
			Material* BlurDown = nullptr;
			Material* Apply = nullptr;
			bool HalfResolution = true;
		};

		struct SceneTarget
		{
			Framebuffer* Target = nullptr;
			bool Hdr = true;              // the chain's RGBA16F target, else the caller's colour format for anti-aliasing alone
			TextureFormat Format = TextureFormat::RGBA16F;
			uint32_t Samples = 1;        // above 1, Target is multisampled and read only through Resolved or the depth copy
			Framebuffer* Resolved = nullptr; // single-sample Format image of Target: the chain's input, or the AA-only copy's source
			Material* Resolve = nullptr; // Target's Karis-weighted resolve into Resolved (HDR chain)
			Material* ResolveCopy = nullptr; // Resolved into the caller, when the hardware resolve can't go there directly
			Material* ToneMap = nullptr; // samples this target alone, so its pipelines are built once
			Framebuffer* Ldr = nullptr;  // HDR only: the tone-mapped image FXAA reads, made on first use
			std::array<Material*, Internal::k_FxaaPresetCount> Fxaa = {}; // read Ldr (HDR) or Target (anti-aliasing alone)
			std::unique_ptr<BloomChain> Bloom;
			std::unique_ptr<AmbientOcclusionChain> AmbientOcclusion;
			Framebuffer* DepthCopy = nullptr;
			Material* DepthCopyMaterial = nullptr;
			Material* DepthRestore = nullptr; // writes this target's depth into the caller's
			bool ToneMapBlooms = false;  // its slot 1 holds Bloom's level 0 rather than black
			uint64_t ToneMapLutId = 0;   // GetId() of the LUT in its slot 2, 0 for ClearVolume; the binding may outlive a deleted LUT, so never read it
			// The ExposureState that ToneMap, Resolve and Bloom's Down[0] read at binding 9: NeutralExposure until a
			// view with auto exposure uses this target, then that view's. Switching auto off only clears the flags.
			GraphicsBuffer* Exposure = nullptr;
			uint64_t LastFrame = 0;
		};

		// One per output size, kept while it is used: two scenes of a frame drawing into targets of
		// different sizes (a viewport and a minimap) each keep theirs instead of resizing one back and
		// forth.
		std::vector<SceneTarget> Targets;
		std::unique_ptr<Internal::FullscreenShader> ToneMapShader;
		std::unique_ptr<Internal::FullscreenShader> BloomPrefilterShader;
		std::unique_ptr<Internal::FullscreenShader> BloomDownsampleShader;
		std::unique_ptr<Internal::FullscreenShader> BloomUpsampleShader;
		std::unique_ptr<Internal::FullscreenShader> AmbientOcclusionSampleShader;
		std::unique_ptr<Internal::FullscreenShader> AmbientOcclusionBlurShader;
		std::unique_ptr<Internal::FullscreenShader> AmbientOcclusionApplyShader;
		std::unique_ptr<Internal::FullscreenShader> DepthCopyShader;
		std::unique_ptr<Internal::FullscreenShader> DepthCopyMultisampleShader;
		std::unique_ptr<Internal::FullscreenShader> DepthRestoreShader;
		std::array<std::unique_ptr<Internal::FullscreenShader>, 3> ResolveShaders; // 2, 4 and 8 samples
		std::unique_ptr<Internal::FullscreenShader> ResolveCopyShader;
		std::vector<uint64_t> MsaaWarned;
		std::vector<MsaaFailure> MsaaFailed;
		std::array<std::unique_ptr<Internal::FullscreenShader>, Internal::k_FxaaPresetCount> FxaaShaders;
		// What the tone map's bloom slot samples while bloom is off, so its binding set stays complete.
		Texture* Black = nullptr;
		// What the AO apply pass's volume slot samples with no froxel volume: transmittance 1. The same
		// format and dimension as Renderer3D's volume, so switching between them only re-bakes the set.
		// Also the tone map's LUT slot while the grade has no LUT.
		Texture* ClearVolume = nullptr;
		uint64_t LutWarnedId = 0;
		// Never written: AdaptedEV 0, so a consumer with its flag off or no view of its own reads a valid buffer.
		GraphicsBuffer* NeutralExposure = nullptr;
		bool NeutralExposureWarned = false;

		// One per view, apart from the scene targets: which target serves which Begin depends on the order of
		// the frame's Begins, and a view's eye must not jump when its target changes. Keyed by
		// Internal::MakeExposureKey.
		struct ExposureView
		{
			uint64_t Key = 0;
			uint64_t LastFrame = 0;
			GraphicsBuffer* State = nullptr; // ExposureState in AutoExposure.glsl
			GraphicsBuffer* Bins = nullptr;
			ComputePass* Histogram = nullptr;
			ComputePass* Adapt = nullptr;
			uint64_t BoundSourceId = 0; // rebinding every frame would rebuild the pass's binding set
			double LastStepTime = -1.0;
			bool Reset = true;
			// Shared with the readback's callback, which runs at a later frame's start.
			std::shared_ptr<std::optional<Internal::ExposureReadout>> Readout = std::make_shared<std::optional<Internal::ExposureReadout>>();
		};
		std::vector<ExposureView> ExposureViews;
		std::unique_ptr<Internal::FullscreenShader> AutoExposureHistogramShader;
		std::unique_ptr<Internal::FullscreenShader> AutoExposureAdaptShader;
		bool AutoExposureFailed = false;
		bool AutoExposureDispatchWarned = false;
		bool ExposureReadback = false;
		uint64_t ExposureReadbackLeaseUntil = 0;
		bool ExposureReadbackOn(uint64_t frame) const { return ExposureReadback || frame < ExposureReadbackLeaseUntil; }
		void ClearExposureReadouts()
		{
			for (ExposureView& view : ExposureViews)
				view.Readout->reset();
		}
		// The keys (ordinal 0) the frame's HDR Begins took so far, to count a repeated one's ordinal.
		std::vector<uint64_t> FrameExposureKeys;
		uint64_t FrameExposureKeysFrame = UINT64_MAX;
		uint64_t NextViewKey = 0;
		bool ResetNextView = false;
		uint64_t CurrentExposureKey = 0;
		std::chrono::steady_clock::time_point Epoch = std::chrono::steady_clock::now();

		bool Active = false;
		bool Skipped = false;
		Framebuffer* Caller = nullptr;
		std::optional<Viewport> CallerViewport;
		Framebuffer* Current = nullptr;
		SceneTarget* CurrentTarget = nullptr; // into Targets, which nothing grows between Begin and End
		PostProcessSettings Settings;
		glm::mat4 Projection{ 1.0f };
		glm::vec4 Fog{ 0.0f };
		float FogOpacity = 0.0f;
		Texture* Volume = nullptr;
		glm::vec4 VolumeParams{ 0.0f };
		glm::vec4 VolumeGrid{ 0.0f };
		bool HasProjection = false;
		bool AmbientOcclusionApplied = false;
		bool DepthCopied = false;

		Statistics Stats;
		uint64_t StatsFrame = 0;
		bool NestedWarned = false;
		bool NoProjectionWarned = false;
		bool DepthOnlyWarned = false;

		static constexpr uint64_t k_MaxIdleFrames = 300;

		// The count the device gives MSAA for this colour format and D32 (1 when it has none), with one
		// warning per distinct request and device when it isn't the one asked for.
		uint32_t PickMsaaSamples(uint32_t requested, TextureFormat format)
		{
			if (!Internal::IsMsaaResolvableFormat(format))
			{
				const uint64_t key = (static_cast<uint64_t>(requested) << 32) | 0x80000000u | static_cast<uint32_t>(format);
				if (std::find(MsaaWarned.begin(), MsaaWarned.end(), key) == MsaaWarned.end())
				{
					MsaaWarned.push_back(key);
					DE_CORE_WARN("PostProcessStack: MSAA can't resolve this render target's colour format; the frame is not multisampled.");
				}
				return 1;
			}
			const uint32_t mask = Internal::GetSupportedSampleCounts(format) & Internal::GetSupportedSampleCounts(TextureFormat::D32);
			const uint32_t samples = Internal::ChooseMsaaSamples(requested, mask);
			if (samples != std::clamp(requested, 2u, 8u))
			{
				const uint64_t key = (static_cast<uint64_t>(requested) << 32) | mask;
				if (std::find(MsaaWarned.begin(), MsaaWarned.end(), key) == MsaaWarned.end())
				{
					MsaaWarned.push_back(key);
					if (samples == 1)
						DE_CORE_WARN("PostProcessStack: {}x MSAA is not supported for the scene formats on this device; the frame is not multisampled.", requested);
					else
						DE_CORE_WARN("PostProcessStack: {}x MSAA is not supported for the scene formats on this device; using {}x.", requested, samples);
				}
			}
			return samples;
		}

		static void ReleaseBloom(BloomChain& bloom)
		{
			for (Material*& material : bloom.Down)
				DestroyAndDelete(material);
			for (Material*& material : bloom.Up)
				DestroyAndDelete(material);
			for (Framebuffer*& level : bloom.Levels)
				DestroyAndDelete(level);
		}

		static void ReleaseAmbientOcclusion(AmbientOcclusionChain& chain)
		{
			DestroyAndDelete(chain.Sample);
			DestroyAndDelete(chain.BlurAcross);
			DestroyAndDelete(chain.BlurDown);
			DestroyAndDelete(chain.Apply);
			DestroyAndDelete(chain.Raw);
			DestroyAndDelete(chain.Blurred);
		}

		static void Release(ExposureView& view)
		{
			DestroyAndDelete(view.Histogram);
			DestroyAndDelete(view.Adapt);
			DestroyAndDelete(view.State);
			DestroyAndDelete(view.Bins);
		}

		// Every HDR Begin takes one, measured or not, so switching auto exposure on for one view never shifts another's.
		uint64_t TakeExposureKey(uint64_t viewKey, uint64_t callerId, uint64_t frame)
		{
			if (FrameExposureKeysFrame != frame)
			{
				FrameExposureKeysFrame = frame;
				FrameExposureKeys.clear();
			}
			const uint64_t first = Internal::MakeExposureKey(viewKey, callerId, 0);
			const uint32_t ordinal = static_cast<uint32_t>(std::count(FrameExposureKeys.begin(), FrameExposureKeys.end(), first));
			FrameExposureKeys.push_back(first);
			return Internal::MakeExposureKey(viewKey, callerId, ordinal);
		}

		ExposureView* FindExposureView(uint64_t key)
		{
			for (ExposureView& view : ExposureViews)
				if (view.Key == key)
					return &view;
			return nullptr;
		}

		// A target still reading a freed view's state goes back to NeutralExposure: its pointer would dangle.
		void ReleaseIdleExposureViews(uint64_t frame)
		{
			for (auto it = ExposureViews.begin(); it != ExposureViews.end();)
			{
				if (!Internal::IsExposureViewIdle(frame, it->LastFrame))
				{
					++it;
					continue;
				}
				for (SceneTarget& target : Targets)
					if (target.Exposure && target.Exposure == it->State)
						BindExposure(target, NeutralExposure);
				Release(*it);
				it = ExposureViews.erase(it);
			}
		}

		ExposureView* EnsureExposureView(uint64_t key, uint64_t frame)
		{
			if (AutoExposureFailed)
				return nullptr;
			if (ExposureView* found = FindExposureView(key))
			{
				found->LastFrame = frame;
				return found;
			}
			if (!AutoExposureHistogramShader)
			{
				AutoExposureHistogramShader = std::make_unique<Internal::FullscreenShader>("AutoExposureHistogram", "AutoExposure.glsl", std::vector<ShaderDefine>{ { "DE_AE_HISTOGRAM", "" } });
				AutoExposureAdaptShader = std::make_unique<Internal::FullscreenShader>("AutoExposureAdapt", "AutoExposure.glsl", std::vector<ShaderDefine>{ { "DE_AE_ADAPT", "" } });
			}

			ExposureView& view = ExposureViews.emplace_back();
			view.Key = key;
			view.LastFrame = frame;
			const Internal::ExposureReadout initial;
			const std::array<uint32_t, 256> zeros = {};
			view.State = GraphicsBuffer::CreateStorageBuffer(sizeof(initial), "AutoExposure state", &initial);
			view.Bins = GraphicsBuffer::CreateStorageBuffer(sizeof(zeros), "AutoExposure bins", zeros.data());
			view.Histogram = ComputePass::Create(ComputePassParams().SetDebugName("AutoExposure histogram").SetShader(AutoExposureHistogramShader->GetShader()));
			view.Adapt = ComputePass::Create(ComputePassParams().SetDebugName("AutoExposure adapt").SetShader(AutoExposureAdaptShader->GetShader()));
			if (!view.State || !view.Bins || !view.Histogram || !view.Adapt)
			{
				Release(view);
				ExposureViews.pop_back();
				AutoExposureFailed = true;
				DE_CORE_ERROR("PostProcessStack: creating the auto exposure passes failed; exposure stays manual.");
				return nullptr;
			}
			view.Histogram->SetStorageBuffer(3, view.Bins);
			view.Histogram->SetSampler(2, Renderer::GetClampSampler());
			view.Adapt->SetStorageBuffer(3, view.Bins);
			view.Adapt->SetStorageBuffer(4, view.State);
			return &view;
		}

		void BindExposure(SceneTarget& target, GraphicsBuffer* state)
		{
			target.Exposure = state;
			target.ToneMap->SetStorageBuffer(9, state);
			if (target.Resolve)
				target.Resolve->SetStorageBuffer(9, state);
			if (target.Bloom)
				target.Bloom->Down[0]->SetStorageBuffer(9, state);
		}

		bool MeasureExposure(SceneTarget& target, ExposureView& view, uint64_t frame)
		{
			Framebuffer* source = target.Resolved ? target.Resolved : target.Target;
			Texture* sourceTexture = source->GetAttachment(0);
			if (view.BoundSourceId != sourceTexture->GetId())
			{
				view.Histogram->SetTexture(1, sourceTexture);
				view.BoundSourceId = sourceTexture->GetId();
			}

			const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - Epoch).count();
			const uint32_t width = source->GetWidth();
			const uint32_t height = source->GetHeight();
			const Internal::AutoExposurePush push = Internal::MakeAutoExposurePush(Settings.AutoExposure, Internal::AutoExposureStep(now, view.LastStepTime), view.Reset, width, height);
			view.Histogram->SetPushConstants(&push, sizeof(push));
			view.Adapt->SetPushConstants(&push, sizeof(push));

			// A 16 x 16 group covers 32 x 32 pixels: one thread per 2 x 2 block.
			Renderer::BeginGpuTimer("AutoExposure");
			const bool recorded = Renderer::Dispatch(view.Histogram, (width + 31u) / 32u, (height + 31u) / 32u)
				&& Renderer::Dispatch(view.Adapt, 1);
			Renderer::EndGpuTimer();
			if (!recorded)
			{
				if (!AutoExposureDispatchWarned)
				{
					DE_CORE_WARN("PostProcessStack: an auto exposure dispatch failed; the view keeps its previous exposure.");
					AutoExposureDispatchWarned = true;
				}
				return false;
			}
			view.Reset = false;
			view.LastStepTime = now;

			if (ExposureReadbackOn(frame) && frame % 4 == 0)
			{
				view.State->ReadBack([readout = view.Readout](const std::vector<uint8_t>& bytes)
				{
					if (bytes.size() < sizeof(Internal::ExposureReadout))
						return;
					Internal::ExposureReadout state;
					std::memcpy(&state, bytes.data(), sizeof(state));
					*readout = state;
				});
			}
			return true;
		}

		static void Release(SceneTarget& target)
		{
			if (target.Bloom)
				ReleaseBloom(*target.Bloom);
			target.Bloom.reset();
			if (target.AmbientOcclusion)
				ReleaseAmbientOcclusion(*target.AmbientOcclusion);
			target.AmbientOcclusion.reset();
			DestroyAndDelete(target.DepthCopyMaterial);
			DestroyAndDelete(target.DepthCopy);
			DestroyAndDelete(target.DepthRestore);
			for (Material*& fxaa : target.Fxaa)
				DestroyAndDelete(fxaa);
			DestroyAndDelete(target.ToneMap);
			DestroyAndDelete(target.Resolve);
			DestroyAndDelete(target.ResolveCopy);
			DestroyAndDelete(target.Resolved);
			DestroyAndDelete(target.Ldr);
			DestroyAndDelete(target.Target);
		}

		static void ResizeBloom(SceneTarget& target)
		{
			if (!target.Bloom)
				return;
			for (uint32_t level = 0; level < k_BloomLevels; ++level)
				target.Bloom->Levels[level]->Resize(BloomLevelSize(target.Target->GetWidth(), level), BloomLevelSize(target.Target->GetHeight(), level));
		}

		static glm::uvec2 AmbientOcclusionSize(const Framebuffer* target, bool half)
		{
			const uint32_t width = target->GetWidth();
			const uint32_t height = target->GetHeight();
			return half ? glm::uvec2(std::max((width + 1) / 2, 1u), std::max((height + 1) / 2, 1u)) : glm::uvec2(width, height);
		}

		static void ResizeAmbientOcclusion(SceneTarget& target)
		{
			if (!target.AmbientOcclusion)
				return;
			AmbientOcclusionChain& chain = *target.AmbientOcclusion;
			const glm::uvec2 size = AmbientOcclusionSize(target.Target, chain.HalfResolution);
			if (chain.Raw->GetWidth() == size.x && chain.Raw->GetHeight() == size.y)
				return;
			chain.Raw->Resize(size.x, size.y);
			chain.Blurred->Resize(size.x, size.y);
		}

		AmbientOcclusionChain& EnsureAmbientOcclusion(SceneTarget& target, bool half)
		{
			if (target.AmbientOcclusion)
			{
				target.AmbientOcclusion->HalfResolution = half;
				ResizeAmbientOcclusion(target);
				return *target.AmbientOcclusion;
			}

			if (!AmbientOcclusionSampleShader)
			{
				AmbientOcclusionSampleShader = std::make_unique<Internal::FullscreenShader>("PostAmbientOcclusionSample", "PostAmbientOcclusion.glsl", std::vector<ShaderDefine>{ { "DE_AO_SAMPLE", "" } });
				AmbientOcclusionBlurShader = std::make_unique<Internal::FullscreenShader>("PostAmbientOcclusionBlur", "PostAmbientOcclusion.glsl", std::vector<ShaderDefine>{ { "DE_AO_BLUR", "" } });
				AmbientOcclusionApplyShader = std::make_unique<Internal::FullscreenShader>("PostAmbientOcclusionApply", "PostAmbientOcclusion.glsl", std::vector<ShaderDefine>{ { "DE_AO_APPLY", "" } });
			}

			target.AmbientOcclusion = std::make_unique<AmbientOcclusionChain>();
			AmbientOcclusionChain& chain = *target.AmbientOcclusion;
			chain.HalfResolution = half;
			const glm::uvec2 size = AmbientOcclusionSize(target.Target, half);
			auto makeTarget = [&size](const char* name)
			{
				return Framebuffer::Create(FramebufferParams()
					.SetDebugName(name)
					.SetWidth(static_cast<int32_t>(size.x))
					.SetHeight(static_cast<int32_t>(size.y))
					.AddAttachment({ TextureFormat::R8 }));
			};
			chain.Raw = makeTarget("Post AO");
			chain.Blurred = makeTarget("Post AO blurred");

			Texture* depth = target.Samples > 1 ? CopyDepth(target) : target.Target->GetDepthAttachment();
			chain.Sample = AmbientOcclusionSampleShader->CreateMaterial("Post AO sample");
			chain.Sample->SetTexture(0, depth);
			chain.Sample->SetSampler(0, Renderer::GetPointSampler());

			chain.BlurAcross = AmbientOcclusionBlurShader->CreateMaterial("Post AO blur across");
			chain.BlurAcross->SetTexture(0, chain.Raw->GetAttachment(0));
			chain.BlurAcross->SetSampler(0, Renderer::GetPointSampler());
			chain.BlurAcross->SetTexture(1, depth);
			chain.BlurAcross->SetSampler(1, Renderer::GetPointSampler());

			chain.BlurDown = AmbientOcclusionBlurShader->CreateMaterial("Post AO blur down");
			chain.BlurDown->SetTexture(0, chain.Blurred->GetAttachment(0));
			chain.BlurDown->SetSampler(0, Renderer::GetPointSampler());
			chain.BlurDown->SetTexture(1, depth);
			chain.BlurDown->SetSampler(1, Renderer::GetPointSampler());

			// The upsample weighs the four nearest AO texels by depth, which it reads from the copy: the
			// scene target it draws into has the depth bound.
			chain.Apply = AmbientOcclusionApplyShader->CreateMaterial("Post AO apply", BlendMode::Multiply);
			chain.Apply->SetTexture(0, chain.Raw->GetAttachment(0));
			chain.Apply->SetSampler(0, Renderer::GetPointSampler());
			chain.Apply->SetTexture(1, CopyDepth(target));
			chain.Apply->SetSampler(1, Renderer::GetPointSampler());
			chain.Apply->SetTexture(2, EnsureClearVolume());
			chain.Apply->SetSampler(2, Renderer::GetClampSampler());
			return chain;
		}

		Texture* EnsureClearVolume()
		{
			if (!ClearVolume)
			{
				const uint16_t clearTexel[4] = { 0x0000, 0x0000, 0x0000, 0x3C00 };
				ClearVolume = Texture::Create(TextureParams()
					.SetDebugName("Post clear volume")
					.SetWidth(1)
					.SetHeight(1)
					.SetDepth(1)
					.SetFormat(TextureFormat::RGBA16F)
					.SetDimension(TextureDimension::Texture3D)
					.SetInitialData(clearTexel));
			}
			return ClearVolume;
		}

		// The grade's LUT when it can be sampled, else nullptr (warned once per texture).
		Texture* UsableLut(const ColourGradeSettings& grade)
		{
			Texture* lut = grade.Enabled ? grade.Lut : nullptr;
			if (!lut)
				return nullptr;

			const TextureParams& params = lut->GetParams();
			const bool cubic = params.Dimension == TextureDimension::Texture3D && params.Width == params.Height && params.Height == params.Depth
				&& params.Width >= Internal::k_MinLutSize && params.Width <= Internal::k_MaxLutSize;
			// RGBA16F only: the placeholder's format, so swapping LUTs re-bakes the binding set and never rebuilds pipelines.
			if (cubic && params.Format == TextureFormat::RGBA16F && params.IsShaderResource)
				return lut;

			if (LutWarnedId != lut->GetId())
			{
				LutWarnedId = lut->GetId();
				DE_CORE_WARN("PostProcessStack: the colour grade's Lut '{}' is not a sampled cubic RGBA16F Texture3D of {} to {} texels a side; it is ignored.",
					params.DebugName, Internal::k_MinLutSize, Internal::k_MaxLutSize);
			}
			return nullptr;
		}

		// The scene depth as an R32F texture, for a pass that reads it while drawing into the scene target
		// (whose depth is bound): drawn once per Begin.
		Texture* CopyDepth(SceneTarget& target)
		{
			if (!target.DepthCopy)
			{
				target.DepthCopy = Framebuffer::Create(FramebufferParams()
					.SetDebugName("Post scene depth copy")
					.SetWidth(static_cast<int32_t>(target.Target->GetWidth()))
					.SetHeight(static_cast<int32_t>(target.Target->GetHeight()))
					.AddAttachment({ TextureFormat::R32F }));
				if (target.Samples > 1)
				{
					if (!DepthCopyMultisampleShader)
						DepthCopyMultisampleShader = std::make_unique<Internal::FullscreenShader>("PostDepthCopyMultisample", "PostDepthCopy.glsl", std::vector<ShaderDefine>{ { "DE_DEPTH_MULTISAMPLE", "" } });
					target.DepthCopyMaterial = DepthCopyMultisampleShader->CreateMaterial("Post depth copy");
					Internal::MaterialAccess::BindTexture(target.DepthCopyMaterial, 0, target.Target->GetDepthAttachment());
				}
				else
				{
					if (!DepthCopyShader)
						DepthCopyShader = std::make_unique<Internal::FullscreenShader>("PostDepthCopy", "PostDepthCopy.glsl");
					target.DepthCopyMaterial = DepthCopyShader->CreateMaterial("Post depth copy");
					target.DepthCopyMaterial->SetTexture(0, target.Target->GetDepthAttachment());
					target.DepthCopyMaterial->SetSampler(0, Renderer::GetPointSampler());
				}
			}

			if (!DepthCopied)
			{
				Internal::DrawFullscreen(target.DepthCopyMaterial, target.DepthCopy);
				DepthCopied = true;
			}
			return target.DepthCopy->GetAttachment(0);
		}

		void DrawAmbientOcclusion(SceneTarget& target, const AmbientOcclusionSettings& settings, const glm::mat4& projection, const glm::vec4& fog, float fogOpacity)
		{
			DE_PROFILE_SCOPE("PostProcessStack::AmbientOcclusion");
			Renderer::BeginGpuTimer("AO");

			if (target.Samples > 1)
				CopyDepth(target);
			AmbientOcclusionChain& chain = EnsureAmbientOcclusion(target, settings.HalfResolution);
			const float radius = std::max(FiniteOr(settings.Radius, 0.5f), 1e-3f);
			const float width = static_cast<float>(chain.Raw->GetWidth());
			const float height = static_cast<float>(chain.Raw->GetHeight());
			const bool orthographic = projection[3][3] > 0.5f;

			AmbientOcclusionData data;
			data.InverseProjection = glm::inverse(projection);
			data.Params = glm::vec4(radius, std::max(FiniteOr(settings.Intensity, 1.0f), 0.0f) / std::pow(radius, 6.0f),
				std::max(FiniteOr(settings.Bias, 0.02f), 0.0f), std::clamp(FiniteOr(settings.Power, 1.5f), 0.1f, 8.0f));
			data.Target = glm::vec4(1.0f / width, 1.0f / height, 0.5f * height * std::abs(projection[1][1]), orthographic ? 1.0f : 0.0f);
			const glm::vec2 depthTexel(1.0f / static_cast<float>(target.Target->GetWidth()), 1.0f / static_cast<float>(target.Target->GetHeight()));

			data.Blur = glm::vec4(0.0f, 0.0f, depthTexel);
			SetUniformIfChanged(chain.Sample, data);
			Internal::DrawFullscreen(chain.Sample, chain.Raw);

			data.Blur = glm::vec4(1.0f / width, 0.0f, depthTexel);
			SetUniformIfChanged(chain.BlurAcross, data);
			Internal::DrawFullscreen(chain.BlurAcross, chain.Blurred);

			data.Blur = glm::vec4(0.0f, 1.0f / height, depthTexel);
			SetUniformIfChanged(chain.BlurDown, data);
			Internal::DrawFullscreen(chain.BlurDown, chain.Raw);

			CopyDepth(target);
			data.Blur = glm::vec4(0.0f, 0.0f, depthTexel);
			data.Fog = fog;
			data.FogOpacity = glm::vec4(fogOpacity, 0.0f, 0.0f, 0.0f);
			const bool volume = Volume && !orthographic;
			data.VolumeParams = volume ? VolumeParams : glm::vec4(0.0f);
			data.VolumeGrid = volume ? VolumeGrid : glm::vec4(0.0f);
			chain.Apply->SetTexture(2, volume ? Volume : ClearVolume);
			SetUniformIfChanged(chain.Apply, data);
			Internal::DrawFullscreen(chain.Apply, target.Target);
			Renderer::EndGpuTimer();
		}

		BloomChain& EnsureBloom(SceneTarget& target)
		{
			if (target.Bloom)
				return *target.Bloom;

			if (!BloomPrefilterShader)
			{
				BloomPrefilterShader = std::make_unique<Internal::FullscreenShader>("PostBloomPrefilter", "PostBloom.glsl", std::vector<ShaderDefine>{ { "DE_BLOOM_PREFILTER", "" } });
				BloomDownsampleShader = std::make_unique<Internal::FullscreenShader>("PostBloomDownsample", "PostBloom.glsl", std::vector<ShaderDefine>{ { "DE_BLOOM_DOWNSAMPLE", "" } });
				BloomUpsampleShader = std::make_unique<Internal::FullscreenShader>("PostBloomUpsample", "PostBloom.glsl", std::vector<ShaderDefine>{ { "DE_BLOOM_UPSAMPLE", "" } });
			}

			target.Bloom = std::make_unique<BloomChain>();
			BloomChain& bloom = *target.Bloom;
			for (uint32_t level = 0; level < k_BloomLevels; ++level)
			{
				bloom.Levels[level] = Framebuffer::Create(FramebufferParams()
					.SetDebugName(std::format("Post bloom {}", level))
					.SetWidth(static_cast<int32_t>(BloomLevelSize(target.Target->GetWidth(), level)))
					.SetHeight(static_cast<int32_t>(BloomLevelSize(target.Target->GetHeight(), level)))
					.AddAttachment({ TextureFormat::R11G11B10F }));
			}

			for (uint32_t level = 0; level < k_BloomLevels; ++level)
			{
				const Internal::FullscreenShader& shader = level == 0 ? *BloomPrefilterShader : *BloomDownsampleShader;
				Material* down = shader.CreateMaterial(std::format("Post bloom down {}", level));
				down->SetTexture(0, level == 0 ? (target.Resolved ? target.Resolved : target.Target)->GetAttachment(0) : bloom.Levels[level - 1]->GetAttachment(0));
				down->SetSampler(0, Renderer::GetClampSampler());
				if (level == 0)
					down->SetStorageBuffer(9, target.Exposure);
				bloom.Down[level] = down;
			}

			for (uint32_t level = 0; level + 1 < k_BloomLevels; ++level)
			{
				Material* up = BloomUpsampleShader->CreateMaterial(std::format("Post bloom up {}", level), BlendMode::Additive);
				up->SetTexture(0, bloom.Levels[level + 1]->GetAttachment(0));
				up->SetSampler(0, Renderer::GetClampSampler());
				bloom.Up[level] = up;
			}
			return bloom;
		}

		void DrawBloom(SceneTarget& target, const BloomSettings& settings, float autoExposure)
		{
			DE_PROFILE_SCOPE("PostProcessStack::Bloom");
			Renderer::BeginGpuTimer("Bloom");

			BloomChain& bloom = EnsureBloom(target);
			const float threshold = std::max(FiniteOr(settings.Threshold, 1.0f), 0.0f);
			const float knee = std::max(FiniteOr(settings.Knee, 0.1f), 1e-4f);
			const float radius = std::clamp(FiniteOr(settings.Radius, 1.0f), 0.0f, 8.0f);

			for (uint32_t level = 0; level < k_BloomLevels; ++level)
			{
				BloomData data;
				data.Source = TexelOf(level == 0 ? target.Target : bloom.Levels[level - 1]);
				data.Threshold = glm::vec4(threshold, knee, level == 0 ? autoExposure : 0.0f, 0.0f);
				SetUniformIfChanged(bloom.Down[level], data);
				Internal::DrawFullscreen(bloom.Down[level], bloom.Levels[level]);
			}

			for (uint32_t level = k_BloomLevels - 1; level-- > 0;)
			{
				BloomData data;
				data.Source = TexelOf(bloom.Levels[level + 1], radius);
				SetUniformIfChanged(bloom.Up[level], data);
				Internal::DrawFullscreen(bloom.Up[level], bloom.Levels[level]);
			}

			Renderer::EndGpuTimer();
		}

		static uint64_t TargetBytes(const SceneTarget& target)
		{
			uint64_t bytes = static_cast<uint64_t>(target.Target->GetWidth()) * target.Target->GetHeight() * target.Samples * (GetBytesPerPixel(target.Format) + GetBytesPerPixel(TextureFormat::D32));
			if (target.Resolved)
				bytes += static_cast<uint64_t>(target.Resolved->GetWidth()) * target.Resolved->GetHeight() * GetBytesPerPixel(target.Format);
			if (target.Ldr)
				bytes += static_cast<uint64_t>(target.Ldr->GetWidth()) * target.Ldr->GetHeight() * GetBytesPerPixel(LdrFormat(target));
			if (target.Bloom)
			{
				for (const Framebuffer* level : target.Bloom->Levels)
					bytes += static_cast<uint64_t>(level->GetWidth()) * level->GetHeight() * GetBytesPerPixel(TextureFormat::R11G11B10F);
			}
			if (target.AmbientOcclusion)
				bytes += 2ull * target.AmbientOcclusion->Raw->GetWidth() * target.AmbientOcclusion->Raw->GetHeight() * GetBytesPerPixel(TextureFormat::R8);
			if (target.DepthCopy)
				bytes += static_cast<uint64_t>(target.DepthCopy->GetWidth()) * target.DepthCopy->GetHeight() * GetBytesPerPixel(TextureFormat::R32F);
			return bytes;
		}

		static TextureFormat LdrFormat(const SceneTarget& target)
		{
			return target.Ldr ? target.Ldr->GetParams().Attachments[0].Format : TextureFormat::Unknown;
		}

		// The image FXAA reads after the tone map; the swap chain can't be sampled, so the tone map can't
		// go straight into it. RGBA8 for an SDR output, RGBA16F for the HDR composite so the headroom
		// above paper white survives.
		Framebuffer* EnsureLdr(SceneTarget& target, TextureFormat format)
		{
			if (target.Ldr && LdrFormat(target) != format)
			{
				for (Material*& fxaa : target.Fxaa)
					DestroyAndDelete(fxaa);
				DestroyAndDelete(target.Ldr);
			}
			if (!target.Ldr)
			{
				target.Ldr = Framebuffer::Create(FramebufferParams()
					.SetDebugName("Post tone-mapped")
					.SetWidth(static_cast<int32_t>(target.Target->GetWidth()))
					.SetHeight(static_cast<int32_t>(target.Target->GetHeight()))
					.AddAttachment({ format }));
			}
			return target.Ldr;
		}

		Material* EnsureFxaa(SceneTarget& target, FxaaQuality quality)
		{
			const uint32_t index = Internal::GetFxaaPresetIndex(quality);
			if (!FxaaShaders[index])
			{
				static constexpr const char* k_Names[Internal::k_FxaaPresetCount] = { "PostFxaaLow", "PostFxaaMedium", "PostFxaaHigh" };
				FxaaShaders[index] = std::make_unique<Internal::FullscreenShader>(k_Names[index], "PostFxaa.glsl",
					std::vector<ShaderDefine>{ { "DE_FXAA_PRESET", std::to_string(Internal::GetFxaaPreset(quality)) } });
			}
			if (!target.Fxaa[index])
			{
				// End made Ldr in this frame's format before the tone map drew into it.
				const Framebuffer* source = target.Hdr ? target.Ldr : target.Target;
				target.Fxaa[index] = FxaaShaders[index]->CreateMaterial("Post FXAA");
				target.Fxaa[index]->SetTexture(0, source->GetAttachment(0));
				target.Fxaa[index]->SetSampler(0, Renderer::GetClampSampler());
			}
			return target.Fxaa[index];
		}

		Framebuffer* EnsureResolved(SceneTarget& target)
		{
			if (!target.Resolved)
			{
				target.Resolved = Framebuffer::Create(FramebufferParams()
					.SetDebugName("Post resolved scene")
					.SetWidth(static_cast<int32_t>(target.Target->GetWidth()))
					.SetHeight(static_cast<int32_t>(target.Target->GetHeight()))
					.AddAttachment({ target.Format }));
			}
			return target.Resolved;
		}

		Material* EnsureResolve(SceneTarget& target)
		{
			if (!target.Resolve)
			{
				const uint32_t index = target.Samples == 2 ? 0u : (target.Samples == 4 ? 1u : 2u);
				if (!ResolveShaders[index])
				{
					static constexpr const char* k_Names[3] = { "PostResolve2", "PostResolve4", "PostResolve8" };
					ResolveShaders[index] = std::make_unique<Internal::FullscreenShader>(k_Names[index], "PostResolve.glsl",
						std::vector<ShaderDefine>{ { "DE_RESOLVE_SAMPLES", std::to_string(target.Samples) } });
				}
				target.Resolve = ResolveShaders[index]->CreateMaterial("Post MSAA resolve");
				Internal::MaterialAccess::BindTexture(target.Resolve, 0, target.Target->GetAttachment(0));
				target.Resolve->SetStorageBuffer(9, target.Exposure);
			}
			return target.Resolve;
		}

		Material* EnsureResolveCopy(SceneTarget& target)
		{
			if (!target.ResolveCopy)
			{
				if (!ResolveCopyShader)
					ResolveCopyShader = std::make_unique<Internal::FullscreenShader>("PostResolveCopy", "PostResolve.glsl", std::vector<ShaderDefine>{ { "DE_RESOLVE_COPY", "" } });
				target.ResolveCopy = ResolveCopyShader->CreateMaterial("Post resolve copy");
				target.ResolveCopy->SetTexture(0, EnsureResolved(target)->GetAttachment(0));
			}
			return target.ResolveCopy;
		}

		// The multisampled scene target into the caller, exactly: the hardware resolve, straight into the
		// caller's colour when that can be a resolve destination (a single-sample texture of the same
		// size and format), else into Resolved and copied over, which also covers the swap chain and a
		// viewport's sub-rectangle.
		void ResolveIntoCaller(SceneTarget& target)
		{
			Internal::CommandList* list = Internal::RendererBackend::TryGetRecordingCommandList();
			if (!list)
				return;

			Texture* source = target.Target->GetAttachment(0);
			const bool hasColour = Caller && !Caller->GetParams().Attachments.empty();
			Texture* callerColour = hasColour ? Caller->GetAttachment(0) : nullptr;
			const bool direct = callerColour && !CallerViewport && Internal::GetTextureSampleCount(callerColour) == 1
				&& Caller->GetParams().Attachments[0].Format == target.Format
				&& Caller->GetWidth() == target.Target->GetWidth() && Caller->GetHeight() == target.Target->GetHeight();
			if (direct)
			{
				list->ResolveTexture(callerColour, source);
				return;
			}

			list->ResolveTexture(EnsureResolved(target)->GetAttachment(0), source);
			Material* copy = EnsureResolveCopy(target);
			if (CallerViewport)
				Internal::DrawFullscreen(copy, Caller, *CallerViewport);
			else
				Internal::DrawFullscreen(copy, Caller);
		}

		// nullptr when the multisampled target can't be made: the caller falls back to one sample.
		SceneTarget* AcquireTarget(uint32_t width, uint32_t height, uint64_t frame, const Internal::SceneTargetKind& kind, TextureFormat ldrFormat)
		{
			for (auto it = Targets.begin(); it != Targets.end();)
			{
				if (frame > it->LastFrame + k_MaxIdleFrames)
				{
					Release(*it);
					it = Targets.erase(it);
					continue;
				}
				++it;
			}

			auto matchOf = [&](const SceneTarget& target)
			{
				return Internal::MatchSceneTarget(Internal::SceneTargetKind{ target.Hdr, target.Format, target.Samples },
					target.Target->GetWidth(), target.Target->GetHeight(), kind, width, height);
			};

			// One target per Begin of a frame: two scenes sharing one would swap its tone map's bloom
			// slot (a pipeline rebuild), resize its AO targets and spend its uniform buffer's Vulkan
			// writes back and forth every frame. Likewise a target whose Ldr is already in the wanted
			// format comes first, so an HDR composite output and an SDR one don't swap a target and
			// recreate its Ldr each frame.
			for (int pass = ldrFormat == TextureFormat::Unknown ? 1 : 0; pass < 2; ++pass)
			{
				for (SceneTarget& target : Targets)
				{
					if (target.LastFrame != frame && matchOf(target) == Internal::SceneTargetMatch::Exact
						&& (pass == 1 || !target.Ldr || LdrFormat(target) == ldrFormat))
					{
						target.LastFrame = frame;
						return &target;
					}
				}
			}

			// A target no output of this frame uses yet is resized in place, so a window being dragged
			// to a new size doesn't leave one target per size behind. Only within its kind: its pipelines,
			// bindings and sample count are built for it.
			for (SceneTarget& target : Targets)
			{
				if (target.LastFrame != frame && matchOf(target) == Internal::SceneTargetMatch::Resize)
				{
					target.Target->Resize(width, height);
					if (target.Ldr)
						target.Ldr->Resize(width, height);
					if (target.Resolved)
						target.Resolved->Resize(width, height);
					ResizeBloom(target);
					ResizeAmbientOcclusion(target);
					if (target.DepthCopy)
						target.DepthCopy->Resize(width, height);
					target.LastFrame = frame;
					return &target;
				}
			}

			const MsaaFailure failure{ kind, width, height };
			if (kind.Samples > 1 && std::find(MsaaFailed.begin(), MsaaFailed.end(), failure) != MsaaFailed.end())
				return nullptr;

			// The same size at another sample count is the user switching 2x, 4x and 8x: an idle one is
			// freed now rather than kept for k_MaxIdleFrames.
			for (auto it = Targets.begin(); it != Targets.end();)
			{
				if (it->LastFrame < frame && it->Hdr == kind.Hdr && it->Format == kind.Format && it->Samples != kind.Samples
					&& it->Target->GetWidth() == width && it->Target->GetHeight() == height)
				{
					Release(*it);
					it = Targets.erase(it);
					continue;
				}
				++it;
			}

			const FramebufferParams params = FramebufferParams()
				.SetDebugName(kind.Samples > 1 ? std::format("Post scene target ({}x MSAA)", kind.Samples) : std::string(kind.Hdr ? "Post scene target" : "Post anti-aliasing scene target"))
				.SetWidth(static_cast<int32_t>(width))
				.SetHeight(static_cast<int32_t>(height))
				.AddAttachment({ kind.Format })
				.SetDepthSampleable(true);
			// The tone map's binding set needs a buffer at binding 9; without one the HDR chain can't run.
			if (kind.Hdr && !NeutralExposure)
			{
				const Internal::ExposureReadout neutral;
				NeutralExposure = GraphicsBuffer::CreateStorageBuffer(sizeof(neutral), "AutoExposure neutral state", &neutral);
				if (!NeutralExposure)
				{
					if (!NeutralExposureWarned)
						DE_CORE_ERROR("PostProcessStack: creating the neutral exposure state failed; the HDR chain is skipped.");
					NeutralExposureWarned = true;
					return nullptr;
				}
			}
			Framebuffer* framebuffer = kind.Samples > 1 ? Internal::CreateMultisampleFramebuffer(params, kind.Samples) : Framebuffer::Create(params);
			if (!framebuffer)
			{
				if (kind.Samples > 1)
					MsaaFailed.push_back(failure);
				return nullptr;
			}

			SceneTarget& target = Targets.emplace_back();
			target.Hdr = kind.Hdr;
			target.Format = kind.Format;
			target.Samples = kind.Samples;
			target.Target = framebuffer;
			if (kind.Hdr)
			{
				if (!ToneMapShader)
				{
					ToneMapShader = std::make_unique<Internal::FullscreenShader>("PostToneMap", "PostToneMap.glsl");
					const uint32_t black = 0xFF000000;
					Black = Texture::CreateFromData(1, 1, &black, TextureFormat::RGBA, "Post black");
				}
				target.Exposure = NeutralExposure;
				target.ToneMap = ToneMapShader->CreateMaterial("Post tone map");
				target.ToneMap->SetStorageBuffer(9, target.Exposure);
				if (kind.Samples > 1)
				{
					EnsureResolve(target);
					EnsureResolved(target);
				}
				target.ToneMap->SetTexture(0, (target.Resolved ? target.Resolved : target.Target)->GetAttachment(0));
				target.ToneMap->SetSampler(0, Renderer::GetPointSampler());
				target.ToneMap->SetTexture(1, Black);
				target.ToneMap->SetSampler(1, Renderer::GetClampSampler());
				target.ToneMap->SetTexture(2, EnsureClearVolume());
				target.ToneMap->SetSampler(2, Renderer::GetClampSampler());
			}
			target.LastFrame = frame;
			return &target;
		}
	};

	PostProcessStack::PostProcessStack()
		: m_Data(std::make_unique<Data>())
	{
	}

	PostProcessStack::~PostProcessStack()
	{
		Shutdown();
	}

	void PostProcessStack::Shutdown()
	{
		for (Data::SceneTarget& target : m_Data->Targets)
			Data::Release(target);
		m_Data->Targets.clear();
		for (Data::ExposureView& view : m_Data->ExposureViews)
			Data::Release(view);
		m_Data->ExposureViews.clear();
		m_Data->AutoExposureHistogramShader.reset();
		m_Data->AutoExposureAdaptShader.reset();
		m_Data->AutoExposureFailed = false;
		m_Data->AutoExposureDispatchWarned = false;
		m_Data->FrameExposureKeys.clear();
		m_Data->FrameExposureKeysFrame = UINT64_MAX;
		m_Data->NextViewKey = 0;
		m_Data->ResetNextView = false;
		m_Data->CurrentExposureKey = 0;
		m_Data->ToneMapShader.reset();
		m_Data->BloomPrefilterShader.reset();
		m_Data->BloomDownsampleShader.reset();
		m_Data->BloomUpsampleShader.reset();
		m_Data->AmbientOcclusionSampleShader.reset();
		m_Data->AmbientOcclusionBlurShader.reset();
		m_Data->AmbientOcclusionApplyShader.reset();
		m_Data->DepthCopyShader.reset();
		m_Data->DepthCopyMultisampleShader.reset();
		m_Data->DepthRestoreShader.reset();
		for (auto& shader : m_Data->ResolveShaders)
			shader.reset();
		m_Data->ResolveCopyShader.reset();
		for (auto& shader : m_Data->FxaaShaders)
			shader.reset();
		DestroyAndDelete(m_Data->Black);
		DestroyAndDelete(m_Data->ClearVolume);
		m_Data->LutWarnedId = 0;
		DestroyAndDelete(m_Data->NeutralExposure);
		m_Data->NeutralExposureWarned = false;
		m_Data->Active = false;
	}

	void PostProcessStack::Begin(const PostProcessSettings& settings, const glm::mat4& projection)
	{
		Begin(settings);
		if (m_Data->Active)
		{
			m_Data->Projection = projection;
			m_Data->HasProjection = true;
		}
	}

	void PostProcessStack::Begin(const PostProcessSettings& settings)
	{
		Data& data = *m_Data;
		const uint64_t viewKey = std::exchange(data.NextViewKey, 0);
		const bool resetView = std::exchange(data.ResetNextView, false);
		if (data.Active || data.Skipped)
		{
			if (!data.NestedWarned)
			{
				DE_CORE_WARN("PostProcessStack::Begin called again before End; the second Begin is ignored.");
				data.NestedWarned = true;
			}
			return;
		}

		if ((!settings.Enabled && settings.AntiAliasing.Mode == AntiAliasingMode::None) || Renderer::IsFrameSkipped())
		{
			data.Skipped = true;
			return;
		}

		data.Caller = Renderer::GetRenderTarget();
		// Anti-aliasing alone draws the scene in the caller's own colour format, so blending rounds as it
		// would without the stack. The swap chain's is taken as RGBA8_UNORM, or RGBA16F for the HDR composite.
		const bool hdr = settings.Enabled;
		TextureFormat format = TextureFormat::RGBA16F;
		if (!hdr)
		{
			format = Internal::RendererBackend::GetSwapChainColorFormat() == TextureFormat::RGBA16F ? TextureFormat::RGBA16F : TextureFormat::RGBA8_UNORM;
			if (data.Caller)
			{
				const std::vector<FramebufferAttachment>& attachments = data.Caller->GetParams().Attachments;
				if (attachments.empty() || attachments[0].Format == TextureFormat::Unknown)
				{
					if (!data.DepthOnlyWarned)
					{
						DE_CORE_WARN("PostProcessStack: anti-aliasing alone needs a render target with a colour attachment; this Begin is ignored.");
						data.DepthOnlyWarned = true;
					}
					data.Skipped = true;
					return;
				}
				format = attachments[0].Format;
			}
		}
		uint32_t samples = 1;
		if (settings.AntiAliasing.Mode == AntiAliasingMode::MSAA)
		{
			samples = data.PickMsaaSamples(settings.AntiAliasing.MsaaSamples, format);
			if (!hdr && samples == 1)
			{
				data.Stats.AntiAliasing = AntiAliasingMode::None;
				data.Stats.MsaaSamples = 1;
				data.Skipped = true;
				return;
			}
		}
		data.CallerViewport = Renderer::GetViewport();
		const Framebuffer* output = data.Caller ? data.Caller : Renderer::GetSwapChainFramebuffer();
		uint32_t width = std::max(output->GetWidth(), 1u);
		uint32_t height = std::max(output->GetHeight(), 1u);
		// Within a viewport (one view of a split screen) the scene target is the viewport's size, and
		// End tone-maps into the viewport alone.
		if (data.CallerViewport)
		{
			width = std::max(static_cast<uint32_t>(std::lround(data.CallerViewport->Width)), 1u);
			height = std::max(static_cast<uint32_t>(std::lround(data.CallerViewport->Height)), 1u);
		}
		const uint64_t frame = Renderer::GetFrameIndex();
		// Taken before the target, so a Begin that fails to get one still holds its ordinal. The swap chain's
		// framebuffer changes with its image and its recreation: it counts as 0.
		const uint64_t callerId = data.Caller && !Internal::RendererBackend::IsSwapChainFramebuffer(data.Caller) ? data.Caller->GetId() : 0;
		const uint64_t exposureKey = hdr ? data.TakeExposureKey(viewKey, callerId, frame) : 0;
		TextureFormat ldrFormat = TextureFormat::Unknown;
		if (hdr && settings.AntiAliasing.Mode == AntiAliasingMode::FXAA)
			ldrFormat = Internal::RendererBackend::IsHdrComposite(output) ? TextureFormat::RGBA16F : TextureFormat::RGBA8_UNORM;

		Data::SceneTarget* acquired = data.AcquireTarget(width, height, frame, { hdr, format, samples }, ldrFormat);
		if (!acquired && samples > 1)
		{
			samples = 1;
			if (hdr)
				acquired = data.AcquireTarget(width, height, frame, { hdr, format, samples }, ldrFormat);
		}
		if (!acquired)
		{
			data.Stats.AntiAliasing = AntiAliasingMode::None;
			data.Stats.MsaaSamples = 1;
			data.Skipped = true;
			return;
		}
		Data::SceneTarget& target = *acquired;
		data.CurrentTarget = &target;
		if (hdr)
		{
			data.ReleaseIdleExposureViews(frame);
			data.CurrentExposureKey = exposureKey;
			if (resetView)
				if (Data::ExposureView* view = data.FindExposureView(exposureKey))
					view->Reset = true;
		}
		data.Current = target.Target;
		data.Settings = settings;
		data.Active = true;
		data.HasProjection = false;
		data.Fog = glm::vec4(0.0f);
		data.FogOpacity = 0.0f;
		data.Volume = nullptr;
		data.VolumeParams = glm::vec4(0.0f);
		data.VolumeGrid = glm::vec4(0.0f);
		data.AmbientOcclusionApplied = false;
		data.DepthCopied = false;

		if (data.StatsFrame != frame)
		{
			data.StatsFrame = frame;
			data.Stats.Scenes = 0;
			data.Stats.BloomScenes = 0;
			data.Stats.AmbientOcclusionScenes = 0;
			data.Stats.AntiAliasedScenes = 0;
			data.Stats.DitheredScenes = 0;
			data.Stats.AutoExposureScenes = 0;
			data.Stats.ColourGradedScenes = 0;
		}
		++data.Stats.Scenes;
		data.Stats.LutSize = 0;
		data.Stats.LutBytes = 0;
		data.Stats.AntiAliasing = settings.AntiAliasing.Mode == AntiAliasingMode::MSAA && samples == 1 ? AntiAliasingMode::None : settings.AntiAliasing.Mode;
		data.Stats.MsaaSamples = samples;
		data.Stats.HdrScene = hdr;
		data.Stats.Width = width;
		data.Stats.Height = height;

		Renderer::SetRenderTarget(data.Current);
	}

	void PostProcessStack::ResetAutoExposure()
	{
		m_Data->ResetNextView = true;
	}

	void PostProcessStack::ApplyAmbientOcclusion()
	{
		Data& data = *m_Data;
		if (!data.Active || data.AmbientOcclusionApplied || !data.Settings.Enabled || !data.Settings.AmbientOcclusion.Enabled)
			return;
		data.AmbientOcclusionApplied = true;

		if (!data.HasProjection)
		{
			if (!data.NoProjectionWarned)
			{
				DE_CORE_WARN("PostProcessStack: ambient occlusion needs the camera's projection (Begin(settings, projection)); it is skipped.");
				data.NoProjectionWarned = true;
			}
			return;
		}

		// The passes sample the scene depth, so the scene target can't stay bound while they draw.
		Framebuffer* current = Renderer::GetRenderTarget();
		data.DrawAmbientOcclusion(*data.CurrentTarget, data.Settings.AmbientOcclusion, data.Projection, data.Fog, data.FogOpacity);
		Renderer::SetRenderTarget(current);
		++data.Stats.AmbientOcclusionScenes;
	}

	void PostProcessStack::SetAmbientOcclusionFog(const Fog& fog)
	{
		Data& data = *m_Data;
		if (!data.Active)
			return;
		// Renderer3D::SetFog's rules: anything it would reject would put NaN into the Multiply blend.
		const bool known = fog.Mode == FogMode::Linear || fog.Mode == FogMode::Exponential || fog.Mode == FogMode::ExponentialSquared;
		const bool finite = std::isfinite(fog.Start) && std::isfinite(fog.End) && std::isfinite(fog.Density) && std::isfinite(fog.MaxOpacity);
		if (!known || !finite || fog.Density < 0.0f || (fog.Mode == FogMode::Linear && !(fog.End > fog.Start)))
		{
			data.Fog = glm::vec4(0.0f);
			data.FogOpacity = 0.0f;
			return;
		}
		data.Fog = glm::vec4(fog.Start, fog.End, fog.Density, static_cast<float>(fog.Mode));
		data.FogOpacity = std::clamp(fog.MaxOpacity, 0.0f, 1.0f);
	}

	Texture* PostProcessStack::CopySceneDepth()
	{
		Data& data = *m_Data;
		if (!data.Active)
			return nullptr;
		return data.CopyDepth(*data.CurrentTarget);
	}

	bool Internal::PostProcessAccess::HasHdrSceneTarget(const PostProcessStack& post, const Framebuffer* target)
	{
		const PostProcessStack::Data& data = *post.m_Data;
		return data.Active && data.Settings.Enabled && data.Current == target;
	}

	bool Internal::PostProcessAccess::ApplyAmbientOcclusion(PostProcessStack& post)
	{
		PostProcessStack::Data& data = *post.m_Data;
		data.DepthCopied = false;
		post.ApplyAmbientOcclusion();
		return data.DepthCopied;
	}

	void Internal::PostProcessAccess::SetAmbientOcclusionVolume(PostProcessStack& post, Texture* volume, const glm::vec4& params, const glm::vec4& grid)
	{
		PostProcessStack::Data& data = *post.m_Data;
		if (!data.Active)
			return;
		data.Volume = volume;
		data.VolumeParams = params;
		data.VolumeGrid = grid;
	}

	void Internal::PostProcessAccess::DropAmbientOcclusionVolume(PostProcessStack& post, const Texture* volume)
	{
		PostProcessStack::Data& data = *post.m_Data;
		if (!data.Active || data.Volume != volume)
			return;
		data.Volume = nullptr;
		data.VolumeParams = glm::vec4(0.0f);
		data.VolumeGrid = glm::vec4(0.0f);
	}

	void Internal::PostProcessAccess::SetExposureReadback(PostProcessStack& post, bool enabled)
	{
		PostProcessStack::Data& data = *post.m_Data;
		// A read from an earlier session of the readback must never pass for a new one.
		if (enabled && !data.ExposureReadback)
			data.ClearExposureReadouts();
		data.ExposureReadback = enabled;
	}

	void Internal::PostProcessAccess::KeepExposureReadback(PostProcessStack& post)
	{
		PostProcessStack::Data& data = *post.m_Data;
		const uint64_t frame = Renderer::GetFrameIndex();
		if (!data.ExposureReadbackOn(frame))
			data.ClearExposureReadouts();
		data.ExposureReadbackLeaseUntil = frame + 8;
	}

	std::optional<Internal::ExposureReadout> Internal::PostProcessAccess::GetLatestExposureState(const PostProcessStack& post)
	{
		const PostProcessStack::Data& data = *post.m_Data;
		if (!data.ExposureReadbackOn(Renderer::GetFrameIndex()))
			return std::nullopt;
		const PostProcessStack::Data::ExposureView* latest = nullptr;
		for (const PostProcessStack::Data::ExposureView& view : data.ExposureViews)
			if (view.Readout->has_value() && (!latest || view.LastFrame >= latest->LastFrame))
				latest = &view;
		return latest ? *latest->Readout : std::nullopt;
	}

	std::optional<Internal::ExposureReadout> Internal::PostProcessAccess::GetExposureState(const PostProcessStack& post, uint64_t key)
	{
		const PostProcessStack::Data& data = *post.m_Data;
		if (!data.ExposureReadbackOn(Renderer::GetFrameIndex()))
			return std::nullopt;
		for (const PostProcessStack::Data::ExposureView& view : data.ExposureViews)
			if (view.Key == key)
				return *view.Readout;
		return std::nullopt;
	}

	uint32_t Internal::PostProcessAccess::GetExposureViewCount(const PostProcessStack& post)
	{
		return static_cast<uint32_t>(post.m_Data->ExposureViews.size());
	}

	void Internal::PostProcessAccess::SetNextViewKey(PostProcessStack& post, uint64_t viewKey)
	{
		post.m_Data->NextViewKey = viewKey;
	}

	void Internal::PostProcessAccess::ResetExposure(PostProcessStack& post)
	{
		for (PostProcessStack::Data::ExposureView& view : post.m_Data->ExposureViews)
			view.Reset = true;
	}

	Texture* Internal::PostProcessAccess::RefreshSceneDepth(PostProcessStack& post, bool current)
	{
		PostProcessStack::Data& data = *post.m_Data;
		if (!data.Active)
			return nullptr;
		if (!current)
			data.DepthCopied = false;
		return data.CopyDepth(*data.CurrentTarget);
	}

	void PostProcessStack::End()
	{
		Data& data = *m_Data;
		if (data.Skipped)
		{
			data.Skipped = false;
			return;
		}
		if (!data.Active)
			return;

		ApplyAmbientOcclusion();
		data.Active = false;
		Renderer::SetRenderTarget(data.Caller);
		if (data.CallerViewport)
			Renderer::SetViewport(*data.CallerViewport);

		DE_PROFILE_SCOPE("PostProcessStack::End");
		Renderer::BeginGpuTimer("Post");

		Data::SceneTarget& target = *data.CurrentTarget;
		const bool antiAlias = data.Settings.AntiAliasing.Mode == AntiAliasingMode::FXAA;
		const bool multisampled = target.Samples > 1;
		if (target.Hdr)
		{
			// The view's state is bound before the resolve, which reads the previous frame's exposure: this frame's
			// is measured from the resolved image.
			const uint64_t frame = Renderer::GetFrameIndex();
			Data::ExposureView* exposureView = data.Settings.AutoExposure.Enabled ? data.EnsureExposureView(data.CurrentExposureKey, frame) : nullptr;
			if (exposureView)
				data.BindExposure(target, exposureView->State);
			const float autoExposure = exposureView ? 1.0f : 0.0f;

			if (multisampled)
			{
				Renderer::BeginGpuTimer("MSAA");
				ResolveData resolveData;
				resolveData.Params.x = std::exp2(std::clamp(FiniteOr(data.Settings.Tone.Exposure, 0.0f), -20.0f, 20.0f));
				resolveData.Params.y = autoExposure;
				SetUniformIfChanged(target.Resolve, resolveData);
				Internal::DrawFullscreen(target.Resolve, target.Resolved);
				Renderer::EndGpuTimer();
				++data.Stats.AntiAliasedScenes;
			}

			// After the resolve and AO, before bloom adds anything: the scene as it will be displayed.
			if (exposureView && data.MeasureExposure(target, *exposureView, frame))
				++data.Stats.AutoExposureScenes;

			const BloomSettings& bloom = data.Settings.Bloom;
			const bool blooms = bloom.Enabled && FiniteOr(bloom.Intensity, 0.0f) > 0.0f;
			if (blooms)
			{
				data.DrawBloom(target, bloom, autoExposure);
				++data.Stats.BloomScenes;
			}

			// Swapping the slot rebuilds the material's pipelines, so it moves only when bloom is switched.
			if (blooms != target.ToneMapBlooms)
			{
				target.ToneMap->SetTexture(1, blooms ? target.Bloom->Levels[0]->GetAttachment(0) : data.Black);
				target.ToneMapBlooms = blooms;
			}

			const ToneMapSettings& tone = data.Settings.Tone;
			const float knee = std::clamp(FiniteOr(tone.Knee, 0.8f), 0.0f, 0.999f);
			ToneMapData toneData;
			toneData.Tone = glm::vec4(
				static_cast<float>(tone.Operator),
				std::exp2(std::clamp(FiniteOr(tone.Exposure, 0.0f), -20.0f, 20.0f)),
				knee,
				std::max(FiniteOr(tone.WhitePoint, 4.0f), knee + 1e-3f));

			toneData.Bloom = glm::vec4(blooms ? FiniteOr(bloom.Intensity, 0.0f) : 0.0f, 0.0f, 0.0f, 0.0f);

			const bool hdrOut = Internal::RendererBackend::IsHdrComposite(data.Caller ? data.Caller : Renderer::GetSwapChainFramebuffer());
			const float encodedPeak = hdrOut ? Internal::RendererBackend::GetHdrEncodedPeak() : 0.0f;
			TextureFormat destination = TextureFormat::RGBA8_UNORM;
			if (antiAlias)
				destination = data.EnsureLdr(target, hdrOut ? TextureFormat::RGBA16F : TextureFormat::RGBA8_UNORM)->GetParams().Attachments[0].Format;
			else if (data.Caller && !Internal::RendererBackend::IsSwapChainFramebuffer(data.Caller))
			{
				const std::vector<FramebufferAttachment>& attachments = data.Caller->GetParams().Attachments;
				destination = attachments.empty() ? TextureFormat::Unknown : attachments[0].Format;
			}
			else
				destination = Internal::RendererBackend::GetSwapChainColorFormat();
			const float dither = Internal::GetDitherAmplitude(data.Settings.Dither, Internal::GetDitherStep(destination));
			toneData.Output = glm::vec4(dither, encodedPeak > 1.0f ? encodedPeak : 0.0f, 0.0f, 0.0f);
			// O2: only a curve may use the headroom above paper white; the output transform clips the rest.
			if (encodedPeak > 1.0f && tone.Operator != ToneMapOperator::None)
				Internal::RendererBackend::MarkHdrHeadroomUsed();
			toneData.Exposure = glm::vec4(autoExposure, 0.0f, 0.0f, 0.0f);
			if (dither > 0.0f)
				++data.Stats.DitheredScenes;
			// Swapping the slot between textures of one format and dimension only re-bakes its binding set.
			Texture* lut = data.UsableLut(data.Settings.Grade);
			const uint64_t lutId = lut ? lut->GetId() : 0;
			if (lutId != target.ToneMapLutId)
			{
				target.ToneMap->SetTexture(2, lut ? lut : data.ClearVolume);
				target.ToneMapLutId = lutId;
			}
			toneData.Grade = Internal::PackColourGrade(data.Settings.Grade, lut ? lut->GetParams().Width : 0);
			const uint32_t gradeFlags = Internal::ColourGradeFlagsOf(toneData.Grade);
			if (gradeFlags != 0)
				++data.Stats.ColourGradedScenes;
			data.Stats.LutSize = (gradeFlags & Internal::ColourGradeLut) ? lut->GetParams().Width : 0;
			if (data.Stats.LutSize)
				for (uint32_t mip = 0; mip < lut->GetParams().MipLevels; ++mip)
					data.Stats.LutBytes += Internal::GetSubresourceBytes(lut->GetParams(), mip);

			SetUniformIfChanged(target.ToneMap, toneData);
			Renderer::BeginGpuTimer("ToneMap");
			if (antiAlias)
				Internal::DrawFullscreen(target.ToneMap, target.Ldr);
			else if (data.CallerViewport)
				Internal::DrawFullscreen(target.ToneMap, data.Caller, *data.CallerViewport);
			else
				Internal::DrawFullscreen(target.ToneMap, data.Caller);
			Renderer::EndGpuTimer();
		}

		if (multisampled && !target.Hdr)
		{
			Renderer::BeginGpuTimer("AA");
			data.ResolveIntoCaller(target);
			Renderer::EndGpuTimer();
			++data.Stats.AntiAliasedScenes;
		}

		if (antiAlias)
		{
			Renderer::BeginGpuTimer("AA");
			Material* fxaa = data.EnsureFxaa(target, data.Settings.AntiAliasing.Fxaa);
			if (data.CallerViewport)
				Internal::DrawFullscreen(fxaa, data.Caller, *data.CallerViewport);
			else
				Internal::DrawFullscreen(fxaa, data.Caller);
			Renderer::EndGpuTimer();
			++data.Stats.AntiAliasedScenes;
		}

		// The 3D pass wrote only the scene target's depth; a later 3D draw into the caller (a gizmo, a
		// custom pass) would otherwise test against an earlier frame's.
		const Framebuffer* caller = data.Caller ? data.Caller : Renderer::GetSwapChainFramebuffer();
		if (caller->GetParams().EnableDepth)
		{
			Texture* restoreDepth = target.Target->GetDepthAttachment();
			if (multisampled)
			{
				data.DepthCopied = false;
				restoreDepth = data.CopyDepth(target);
			}
			if (!target.DepthRestore)
			{
				if (!data.DepthRestoreShader)
					data.DepthRestoreShader = std::make_unique<Internal::FullscreenShader>("PostDepthRestore", "PostDepthCopy.glsl", std::vector<ShaderDefine>{ { "DE_DEPTH_RESTORE", "" } });
				// Multiply by white leaves the colour as the tone map left it; only the depth is written.
				target.DepthRestore = Material::Create(MaterialParams()
					.SetDebugName("Post depth restore")
					.SetShader(data.DepthRestoreShader->GetShader())
					.SetCullMode(CullMode::None)
					.SetDepthTest(true)
					.SetDepthWrite(true)
					.SetDepthCompare(DepthCompare::Always)
					.SetBlendMode(BlendMode::Multiply));
				target.DepthRestore->SetTexture(0, restoreDepth);
				target.DepthRestore->SetSampler(0, Renderer::GetPointSampler());
			}
			if (data.CallerViewport)
				Internal::DrawFullscreen(target.DepthRestore, data.Caller, *data.CallerViewport);
			else
				Internal::DrawFullscreen(target.DepthRestore, data.Caller);
		}

		data.Stats.SceneTargets = static_cast<uint32_t>(data.Targets.size());
		data.Stats.TargetBytes = 0;
		for (const Data::SceneTarget& cached : data.Targets)
			data.Stats.TargetBytes += Data::TargetBytes(cached);

		Renderer::EndGpuTimer();
		data.Current = nullptr;
		data.CurrentTarget = nullptr;
	}

	bool PostProcessStack::IsActive() const
	{
		return m_Data->Active;
	}

	Framebuffer* PostProcessStack::GetSceneTarget() const
	{
		return m_Data->Active ? m_Data->Current : nullptr;
	}

	const PostProcessStack::Statistics& PostProcessStack::GetStatistics() const
	{
		return m_Data->Stats;
	}

}
