#pragma once
#include "Tests/GraphicsTest.h"
#include "Tests/TestChecks.h"

#include <memory>
#include <string>
#include <vector>

namespace Dingo
{

	// Anti-aliasing (PostProcessSettings::AntiAliasing, FXAA) on a tilted white box and a sphere on
	// black. The viewport shows the scene twice side by side, anti-aliasing off on the left and the
	// panel's mode on the right. Start with --aa=fxaa (the default) or --aa=off (nothing on the right
	// either), and --aa-quality=low|medium|high.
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
		Framebuffer* m_SplitTarget = nullptr;
		Framebuffer* m_DepthTarget = nullptr;
		Framebuffer* m_EcsPlain = nullptr;
		Framebuffer* m_EcsFxaa = nullptr;
		Framebuffer* m_Direct = nullptr;
		Framebuffer* m_Overlay = nullptr;
		Framebuffer* m_Fractional = nullptr;
		std::vector<uint8_t> m_PlainPixels;
		std::vector<uint8_t> m_HdrPlainPixels;
		std::vector<uint8_t> m_EcsPlainPixels;
		std::vector<uint8_t> m_FxaaPixels;
		uint32_t m_EcsBaseline = 0;

		Scene* m_EntityScene = nullptr;
		Entity m_EntityCamera;
	};

}
