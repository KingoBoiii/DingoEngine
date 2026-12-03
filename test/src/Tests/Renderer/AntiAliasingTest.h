#pragma once
#include "Tests/GraphicsTest.h"
#include "Tests/TestChecks.h"

#include <memory>
#include <string>
#include <vector>

namespace Dingo
{

	// Anti-aliasing (PostProcessSettings::AntiAliasing, FXAA and MSAA) on a tilted white box and a
	// sphere on black. The viewport shows the scene twice side by side, anti-aliasing off on the left
	// and the panel's mode on the right. Start with --aa=fxaa (the default), --aa=off (nothing on the
	// right either) or --aa=msaa2|msaa4|msaa8, --aa-quality=low|medium|high, and --dither (output
	// dither on both halves, with the HDR chain).
	//
	// On start it checks by readback, on the scene drawn into 8-bit targets: with the HDR chain off
	// FXAA leaves every pixel whose neighbourhood is flat exactly as it was and changes the edge
	// pixels, keeps alpha, does the same for all three qualities and when it follows the tone map
	// (the flat pixels within 1/255 of the chain without it); a Begin whose mode is None draws exactly
	// what drawing without the stack does; inside a viewport it filters that viewport alone, and a
	// viewport on a half-pixel offset isn't blurred; a 3D draw after it depth-tests against the
	// scene; a 2D quad drawn after End keeps its hard edges; every filtered pixel lies within the
	// range of its neighbourhood; and through an entity scene, a camera's PostProcessComponent
	// with the chain disabled and FXAA on gives the same image as drawing it directly (to within
	// how far the two scenes differ without FXAA).
	//
	// The same holds for MSAA (AA-only through a hardware resolve, and in the HDR chain through the
	// weighted resolve), where the depth restore, the viewport and the 2D quad are checked too, and:
	// output dither (PostProcessSettings::Dither) with FXAA after the tone map leaves the pixels that
	// are flat without it exactly as the dithered chain without FXAA has them and still filters the
	// edges, and with FXAA alone or MSAA alone it is ignored, byte for byte;
	// ambient occlusion still darkens a crease, a 1-pixel line far brighter than white has no dark
	// halo and keeps intermediate edge pixels, a request for 2x, 4x or 8x runs at the nearest count
	// the device supports, and Renderer2D refuses a multisampled texture.
	class AntiAliasingTest : public GraphicsTest
	{
	public:
		AntiAliasingTest() = default;
		virtual ~AntiAliasingTest() = default;

	public:
		void Initialize() override;
		void Update(float deltaTime) override;
		void Cleanup() override;
		void Resize(uint32_t width, uint32_t height) override;
		void ImGuiRender() override;

	private:
		void Check(bool condition, const std::string& name) { m_Checks.Check(condition, name); }

		void DrawScene(Renderer3D& renderer) const;
		void DrawInto(Framebuffer* target, const PostProcessSettings& settings);
		void DrawRoomInto(Framebuffer* target, const PostProcessSettings& settings);
		void DrawSplitCase(Framebuffer* target, const PostProcessSettings& settings, const char* prefix);
		void DrawDepthCase(Framebuffer* target, const PostProcessSettings& settings);
		void DrawOverlayCase(Framebuffer* target, const PostProcessSettings& settings);
		void DrawLine(Framebuffer* target, const PostProcessSettings& settings);
		void BuildEntityScene();
		void RunChecks();

	private:
		TestChecks m_Checks;
		bool m_ChecksDone = false;
		std::shared_ptr<int> m_Alive;

		PostProcessSettings m_Settings;
		bool m_Hdr = false;
		float m_Angle = 0.0f;
		bool m_Spin = true;
		uint32_t m_Width = 1;
		uint32_t m_Height = 1;

		Framebuffer* m_Plain = nullptr;
		Framebuffer* m_Fxaa[3] = {};
		Framebuffer* m_NoneMode = nullptr;
		Framebuffer* m_HdrPlain = nullptr;
		Framebuffer* m_HdrFxaa = nullptr;
		Framebuffer* m_HdrDither = nullptr;
		Framebuffer* m_HdrDitherFxaa = nullptr;
		Framebuffer* m_FxaaDither = nullptr;
		Framebuffer* m_MsaaDither = nullptr;
		Framebuffer* m_SplitTarget = nullptr;
		Framebuffer* m_DepthTarget = nullptr;
		Framebuffer* m_EcsPlain = nullptr;
		Framebuffer* m_EcsFxaa = nullptr;
		Framebuffer* m_Direct = nullptr;
		Framebuffer* m_Overlay = nullptr;
		Framebuffer* m_Fractional = nullptr;
		Framebuffer* m_MsaaAa[3] = {};
		Framebuffer* m_MsaaHdr = nullptr;
		Framebuffer* m_MsaaSplit = nullptr;
		Framebuffer* m_MsaaHdrSplit = nullptr;
		Framebuffer* m_MsaaDepthTarget = nullptr;
		Framebuffer* m_MsaaHdrDepthTarget = nullptr;
		Framebuffer* m_MsaaOverlay = nullptr;
		Framebuffer* m_RoomMsaa = nullptr;
		Framebuffer* m_RoomMsaaOccluded = nullptr;
		Framebuffer* m_Line = nullptr;
		Framebuffer* m_LineExposure[2] = {};
		Framebuffer* m_Refusal = nullptr;
		Framebuffer* m_Multisample = nullptr;
		uint32_t m_MsaaPicked[3] = {};
		uint32_t m_MsaaHdrPicked = 0;
		std::vector<uint8_t> m_RoomMsaaPixels;
		std::vector<uint8_t> m_PlainPixels;
		std::vector<uint8_t> m_HdrPlainPixels;
		std::vector<uint8_t> m_EcsPlainPixels;
		std::vector<uint8_t> m_FxaaPixels;
		std::vector<uint8_t> m_HdrDitherPixels;
		std::vector<uint8_t> m_FxaaMediumPixels;
		std::vector<uint8_t> m_MsaaFourPixels;
		uint32_t m_DitherScenes[4] = {};
		uint32_t m_EcsBaseline = 0;

		Scene* m_EntityScene = nullptr;
		Entity m_EntityCamera;
	};

}
