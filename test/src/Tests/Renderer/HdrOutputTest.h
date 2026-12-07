#pragma once
#include "Tests/GraphicsTest.h"
#include "Tests/TestChecks.h"

#include "DingoEngine/Graphics/HdrOutputPass.h"

#include <array>
#include <memory>
#include <string>

namespace Dingo
{

	// HDR display output with no HDR display: the output transform and the composite seam, simulated.
	// The maths: flat patches (white 1.0, grey 0.5, red, 2.0, black) in an RGBA16F target go through the
	// engine's output pass with no dither; HDR10 gives the CPU's PQ codes within 1 (white 594 at 203
	// nits), 2.0 equals white under the SDR clamp and rises above it with the display's headroom, and
	// scRGB gives linear Rec.709 at 80 nits = 1.0 (white 2.5375).
	// The seam: with no simulation the screen target is the back buffer and no composite exists;
	// simulated HDR10 on the next frame makes an RGBA16F composite the screen target (and the swap
	// chain's colour format) and bumps the generation; the simulated back buffer read after the frame
	// holds the PQ encoding of the composite read with it, and under scRGB its linear encoding;
	// simulation off frees both. Then Off, HDR10, scRGB, Off on consecutive frames.
	// The post chain: under simulated HDR10 a Soft chain into the composite rises above 1.0 to the
	// CPU's ToneMapSoftHdr (0.5 unchanged, no dither counted, headroom flagged) while None clips at
	// 1.0 and flags nothing; FXAA, MSAA and an identity LUT keep the 3.0 patch's value; an inverted
	// LUT gives the same 0.7 as the SDR path into an RGBA16F target.
	// The panel switches the simulation once the checks are done; the window shows the composite
	// clipped to SDR.
	class HdrOutputTest : public GraphicsTest
	{
	public:
		HdrOutputTest() = default;
		virtual ~HdrOutputTest() = default;

	public:
		void Initialize() override;
		void Update(float deltaTime) override;
		void Cleanup() override;
		void Resize(uint32_t width, uint32_t height) override;
		void ImGuiRender() override;

	private:
		void Check(bool condition, const std::string& name) { m_Checks.Check(condition, name); }

		void RunMathsChecks();
		void CheckMaths();
		void Step();
		void ReadSeamAfterFrame(int slot);
		void CheckSeam(int slot);
		void RunPostFrame(int index);
		void QueuePostRead(Framebuffer* source, TexturePixels& into);
		void TryCheckPost();
		void CheckPost();

	private:
		TestChecks m_Checks;
		std::shared_ptr<int> m_Alive;
		int m_Stage = 0;
		bool m_StatusRoundTrip = false;
		HdrOutputSettings m_LaunchHdr;

		Shader* m_PatchShader = nullptr;
		Material* m_PatchMaterial = nullptr;
		std::unique_ptr<Internal::HdrOutputPass> m_Pass;

		enum Target { Source, Pq, PqHeadroom, ScRgb, TargetCount };
		std::array<Framebuffer*, TargetCount> m_Targets{};
		std::array<TexturePixels, TargetCount> m_Pixels{};
		uint32_t m_Pending = 0;

		enum SeamSlot { SeamHdr10, SeamScRgb, SeamCount };
		std::array<TexturePixels, SeamCount> m_Composite{};
		std::array<TexturePixels, SeamCount> m_Simulated{};
		std::array<int, SeamCount> m_SeamPending{};

		enum PostFrame { PostSoft, PostClip, PostFxaa, PostMsaa, PostLutIdentity, PostLutInvert, PostFrameCount };
		Material* m_PostMaterial = nullptr;
		Framebuffer* m_LutTarget = nullptr;
		Texture* m_IdentityLut = nullptr;
		Texture* m_InvertLut = nullptr;
		std::array<TexturePixels, PostFrameCount> m_PostPixels{};
		TexturePixels m_LutOwnPixels;
		bool m_SoftHeadroom = false;
		bool m_ClipHeadroom = true;
		uint32_t m_SoftDithered = 99;
		int m_PostFrame = 0;
		uint32_t m_PostPending = 0;
		bool m_PostChecked = false;
		std::string m_PostSummary;

		Framebuffer* m_Hdr10Composite = nullptr;
		uint64_t m_Generation = 0;
		int m_Simulation = 0;
		int m_WaitFrames = 0;
		bool m_RedirectRead = false;
		float m_RedirectBrightest = -1.0f;
	};

}
