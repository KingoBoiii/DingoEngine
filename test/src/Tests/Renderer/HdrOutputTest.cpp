#include "HdrOutputTest.h"

#include "DingoEngine/Graphics/HdrOutputAccess.h"
#include "DingoEngine/Graphics/RendererBackend.h"
#include "DingoEngine/Graphics/SwapChain.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <format>

namespace Dingo
{

	namespace
	{
		constexpr const char* k_PatchShaderSource = R"(
#type vertex
#version 450
#include <DingoEngine/Fullscreen.glsl>

#type fragment
#version 450
layout(location = 0) in vec2 v_TexCoord;
layout(std140, binding = 0) uniform PatchData { vec4 Patches[5]; };
layout(location = 0) out vec4 o_Color;
void main() { o_Color = vec4(Patches[clamp(int(v_TexCoord.x * 5.0), 0, 4)].rgb, 1.0); }
)";

		constexpr uint32_t k_Columns = 5;
		constexpr uint32_t k_ColumnWidth = 8;
		constexpr uint32_t k_Width = k_Columns * k_ColumnWidth;
		constexpr uint32_t k_Height = 8;
		constexpr float k_PaperWhite = Internal::k_DefaultPaperWhiteNits;
		constexpr float k_Peak = Internal::k_DefaultHdrPeakNits;

		enum Patch { White, Grey, Red, Double, Black };

		struct PatchData
		{
			glm::vec4 Patches[k_Columns];
		};

		const glm::vec3 k_Patches[k_Columns] = { glm::vec3(1.0f), glm::vec3(0.5f), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(2.0f), glm::vec3(0.0f) };

		Framebuffer* MakeTarget(const char* name)
		{
			return Framebuffer::Create(FramebufferParams()
				.SetDebugName(name)
				.SetWidth(static_cast<int32_t>(k_Width))
				.SetHeight(static_cast<int32_t>(k_Height))
				.SetEnableDepth(false)
				.AddAttachment({ TextureFormat::RGBA16F }));
		}

		float SrgbToLinear(float c)
		{
			c = (std::max)(c, 0.0f);
			return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
		}

		glm::vec3 SrgbToLinear(const glm::vec3& c)
		{
			return glm::vec3(SrgbToLinear(c.r), SrgbToLinear(c.g), SrgbToLinear(c.b));
		}

		glm::vec3 Rec709ToRec2020(const glm::vec3& c)
		{
			return glm::vec3(
				0.627404f * c.r + 0.329283f * c.g + 0.043313f * c.b,
				0.069097f * c.r + 0.919540f * c.g + 0.011362f * c.b,
				0.016391f * c.r + 0.088013f * c.g + 0.895595f * c.b);
		}

		float PqEncode(float y)
		{
			const float m1 = 2610.0f / 16384.0f;
			const float m2 = 2523.0f / 32.0f;
			const float c1 = 3424.0f / 4096.0f;
			const float c2 = 2413.0f / 128.0f;
			const float c3 = 2392.0f / 128.0f;
			const float p = std::pow(std::clamp(y, 0.0f, 1.0f), m1);
			return std::pow((c1 + c2 * p) / (1.0f + c3 * p), m2);
		}

		glm::vec3 ExpectedPq(const glm::vec3& encoded, float clampMax)
		{
			const glm::vec3 nits = Rec709ToRec2020(SrgbToLinear(glm::min(encoded, glm::vec3(clampMax)))) * k_PaperWhite;
			return glm::vec3(PqEncode(nits.r / 10000.0f), PqEncode(nits.g / 10000.0f), PqEncode(nits.b / 10000.0f));
		}

		glm::vec3 ExpectedScRgb(const glm::vec3& encoded, float clampMax)
		{
			return SrgbToLinear(glm::min(encoded, glm::vec3(clampMax))) * (k_PaperWhite / 80.0f);
		}

		glm::vec3 Column(const TexturePixels& pixels, uint32_t column)
		{
			return glm::vec3(pixels.GetPixel(column * k_ColumnWidth + k_ColumnWidth / 2, k_Height / 2));
		}

		float CodeError(const glm::vec3& actual, const glm::vec3& expected)
		{
			const glm::vec3 d = glm::abs(actual - expected) * 1023.0f;
			return (std::max)({ d.r, d.g, d.b });
		}

		glm::vec3 CompositeColumn(const TexturePixels& pixels, uint32_t column, uint32_t dx = 0)
		{
			const uint32_t x = (column * 2 + 1) * pixels.Width / (2 * k_Columns) + dx;
			return glm::vec3(pixels.GetPixel(x, pixels.Height / 2));
		}

		float SoftCurve(float peak, float knee, float white, float encodedPeak)
		{
			if (peak <= knee)
				return peak;
			const float headroom = encodedPeak - knee;
			const float u = (peak - knee) / headroom;
			const float w = (std::max)((std::max)(white - knee, 1e-4f) / headroom, 1.0f);
			return knee + headroom * (std::min)(u * (1.0f + u / (w * w)) / (1.0f + u), 1.0f);
		}

		PostProcessSettings PostChain(ToneMapOperator op)
		{
			PostProcessSettings settings;
			settings.Enabled = true;
			settings.Tone.Operator = op;
			settings.Tone.Exposure = 0.0f;
			settings.Dither.Enabled = true;
			return settings;
		}

		float Spread(const glm::vec3& a, const glm::vec3& b)
		{
			const glm::vec3 d = glm::abs(a - b);
			return (std::max)({ d.r, d.g, d.b });
		}

		std::string Codes(const glm::vec3& c)
		{
			return std::format("({:.1f}, {:.1f}, {:.1f})", c.r * 1023.0f, c.g * 1023.0f, c.b * 1023.0f);
		}

		std::string Rgb(const glm::vec3& c)
		{
			return std::format("({:.4f}, {:.4f}, {:.4f})", c.r, c.g, c.b);
		}

		const char* FormatName(Internal::HdrOutputFormat format)
		{
			switch (format)
			{
				case Internal::HdrOutputFormat::Hdr10: return "HDR10";
				case Internal::HdrOutputFormat::ScRgb: return "scRGB";
				default: return "SDR";
			}
		}

		Internal::HdrSimulation Simulation(Internal::HdrOutputFormat format)
		{
			Internal::HdrSimulation simulation;
			simulation.Format = format;
			return simulation;
		}
	}

	void HdrOutputTest::Initialize()
	{
		m_Checks.clear();
		m_Alive = std::make_shared<int>(0);
		m_Stage = 0;
		m_StatusRoundTrip = false;
		m_Pending = 0;
		m_SeamPending = {};
		m_Simulation = 0;
		m_WaitFrames = 0;
		m_RedirectRead = false;
		m_RedirectBrightest = -1.0f;
		m_PostFrame = 0;
		m_PostPending = 0;
		m_PostChecked = false;
		m_SoftHeadroom = false;
		m_ClipHeadroom = true;
		m_SoftDithered = 99;
		m_PostSummary.clear();

		m_PatchShader = Shader::CreateFromSource("HdrOutputPatches", k_PatchShaderSource);
		m_PatchMaterial = Material::Create(MaterialParams()
			.SetDebugName("HdrOutputPatches")
			.SetShader(m_PatchShader)
			.SetCullMode(CullMode::None)
			.SetDepthTest(false)
			.SetDepthWrite(false)
			.SetBlendMode(BlendMode::Opaque));
		PatchData data;
		for (uint32_t i = 0; i < k_Columns; ++i)
			data.Patches[i] = glm::vec4(k_Patches[i], 1.0f);
		m_PatchMaterial->SetUniform(data);

		m_PostMaterial = Material::Create(MaterialParams()
			.SetDebugName("HdrOutputPostPatches")
			.SetShader(m_PatchShader)
			.SetCullMode(CullMode::None)
			.SetDepthTest(false)
			.SetDepthWrite(false)
			.SetBlendMode(BlendMode::Opaque));
		PatchData postData;
		const glm::vec3 postPatches[k_Columns] = { glm::vec3(3.0f), glm::vec3(0.5f), glm::vec3(0.3f), glm::vec3(0.0f), glm::vec3(0.0f) };
		for (uint32_t i = 0; i < k_Columns; ++i)
			postData.Patches[i] = glm::vec4(postPatches[i], 1.0f);
		m_PostMaterial->SetUniform(postData);
		m_IdentityLut = Texture::CreateColourLutFromFile("assets/lut/identity17.cube", "HdrOutputTest identity cube");
		m_InvertLut = Texture::CreateColourLutFromFile("assets/lut/invert17.cube", "HdrOutputTest invert cube");
		m_LutTarget = MakeTarget("HdrOutputTest LUT SDR branch");

		m_Pass = std::make_unique<Internal::HdrOutputPass>();
		const char* names[TargetCount] = { "HdrOutputTest source", "HdrOutputTest PQ", "HdrOutputTest PQ headroom", "HdrOutputTest scRGB" };
		for (int i = 0; i < TargetCount; ++i)
			m_Targets[i] = MakeTarget(names[i]);
	}

	void HdrOutputTest::RunMathsChecks()
	{
		Framebuffer* previous = Renderer::GetRenderTarget();
		Renderer::SetRenderTarget(m_Targets[Source]);
		Renderer::Draw(m_PatchMaterial, 3);
		Renderer::SetRenderTarget(previous);

		Internal::HdrOutputParams params;
		params.Dither = false;
		m_Pass->Record(Internal::HdrOutputEncoding::Pq, m_Targets[Source], m_Targets[Pq], params);
		m_Pass->Record(Internal::HdrOutputEncoding::ScRgb, m_Targets[Source], m_Targets[ScRgb], params);
		params.ClampMax = Internal::EncodedPeak(k_Peak, k_PaperWhite);
		m_Pass->Record(Internal::HdrOutputEncoding::Pq, m_Targets[Source], m_Targets[PqHeadroom], params);

		const std::weak_ptr<int> alive = m_Alive;
		for (int i = 0; i < TargetCount; ++i)
		{
			++m_Pending;
			m_Targets[i]->GetAttachment(0)->ReadPixels([this, alive, i](const TexturePixels& pixels)
			{
				if (alive.expired())
					return;
				m_Pixels[i] = pixels;
				if (--m_Pending == 0)
					CheckMaths();
			});
		}
	}

	void HdrOutputTest::CheckMaths()
	{
		bool complete = true;
		for (const TexturePixels& pixels : m_Pixels)
			complete = complete && pixels.Width == k_Width && pixels.Height == k_Height;
		Check(complete, "The patch targets read back whole");
		if (!complete)
			return;

		const float headroom = Internal::EncodedPeak(k_Peak, k_PaperWhite);
		const glm::vec3 white = Column(m_Pixels[Pq], White);
		const bool white594 = std::lround(white.r * 1023.0f) >= 593 && std::lround(white.r * 1023.0f) <= 595
			&& CodeError(white, glm::vec3(white.r)) < 0.01f;
		Check(white594, std::format("HDR10 white at 203 nits is PQ code 594 within 1 on every channel (got {})", Codes(white)));

		float worst = 0.0f;
		std::string detail;
		for (uint32_t column = 0; column < k_Columns; ++column)
		{
			const glm::vec3 actual = Column(m_Pixels[Pq], column);
			const glm::vec3 expected = ExpectedPq(k_Patches[column], 1.0f);
			const float error = CodeError(actual, expected);
			detail += std::format(" {}->{}", Codes(actual), Codes(expected));
			worst = (std::max)(worst, error);
		}
		Check(worst <= 1.0f, std::format("HDR10 codes of white, grey 0.5, red, 2.0 and black match the CPU's within 1 code (worst {:.2f}:{})", worst, detail));

		const glm::vec3 doubled = Column(m_Pixels[Pq], Double);
		Check(doubled == white, std::format("Under the SDR clamp 2.0 encodes as white ({} vs {})", Codes(doubled), Codes(white)));

		const glm::vec3 headroomWhite = Column(m_Pixels[PqHeadroom], White);
		const glm::vec3 headroomDouble = Column(m_Pixels[PqHeadroom], Double);
		const float headroomError = CodeError(headroomDouble, ExpectedPq(k_Patches[Double], headroom));
		Check(headroomWhite == white && headroomDouble.r > white.r + 30.0f / 1023.0f && headroomError <= 1.0f,
			std::format("With the display's headroom white is unchanged and 2.0 rises above it to the CPU's code ({} vs white {}, error {:.2f})",
				Codes(headroomDouble), Codes(headroomWhite), headroomError));

		const glm::vec3 scWhite = Column(m_Pixels[ScRgb], White);
		const glm::vec3 scGrey = Column(m_Pixels[ScRgb], Grey);
		const glm::vec3 scGreyExpected = ExpectedScRgb(k_Patches[Grey], 1.0f);
		const bool scOk = glm::all(glm::lessThan(glm::abs(scWhite - glm::vec3(2.5375f)), glm::vec3(0.004f)))
			&& glm::all(glm::lessThan(glm::abs(scGrey - scGreyExpected), glm::vec3(0.002f)))
			&& Column(m_Pixels[ScRgb], Double) == scWhite;
		Check(scOk, std::format("scRGB white is 203 / 80 = 2.5375, grey 0.5 its linear value times that, and 2.0 clamps to white (white {}, grey {} vs {})",
			Rgb(scWhite), Rgb(scGrey), Rgb(scGreyExpected)));
	}

	void HdrOutputTest::ReadSeamAfterFrame(int slot)
	{
		const std::weak_ptr<int> alive = m_Alive;
		Application::Get().SubmitPostExecution([this, alive, slot]()
		{
			if (alive.expired())
				return;
			Framebuffer* composite = Internal::HdrOutputAccess::GetComposite();
			Framebuffer* simulated = Internal::HdrOutputAccess::GetSimulatedBackBuffer();
			if (!composite || !simulated)
			{
				Check(false, std::format("The {} composite and simulated back buffer exist after the frame", slot == SeamHdr10 ? "HDR10" : "scRGB"));
				return;
			}
			m_SeamPending[slot] = 2;
			auto read = [this, alive, slot](Framebuffer* framebuffer, TexturePixels& into)
			{
				framebuffer->GetAttachment(0)->ReadPixels([this, alive, slot, &into](const TexturePixels& pixels)
				{
					if (alive.expired())
						return;
					into = pixels;
					if (--m_SeamPending[slot] == 0)
						CheckSeam(slot);
				});
			};
			read(composite, m_Composite[slot]);
			read(simulated, m_Simulated[slot]);
		});
	}

	void HdrOutputTest::CheckSeam(int slot)
	{
		const TexturePixels& composite = m_Composite[slot];
		const TexturePixels& simulated = m_Simulated[slot];
		const bool hdr10 = slot == SeamHdr10;
		const char* name = hdr10 ? "HDR10" : "scRGB";
		const bool sized = composite.Width > 0 && composite.Height > 0 && composite.Width == simulated.Width && composite.Height == simulated.Height
			&& composite.Format == TextureFormat::RGBA16F && simulated.Format == TextureFormat::RGBA16F;
		Check(sized, std::format("The {} composite and simulated back buffer read back RGBA16F at the same size ({}x{}, {}x{})",
			name, composite.Width, composite.Height, simulated.Width, simulated.Height));
		if (!sized)
			return;

		constexpr uint32_t k_Samples = 9;
		float worst = 0.0f;
		glm::vec3 worstComposite(0.0f), worstSimulated(0.0f), worstExpected(0.0f);
		uint32_t lit = 0;
		for (uint32_t sy = 0; sy < k_Samples; ++sy)
		{
			for (uint32_t sx = 0; sx < k_Samples; ++sx)
			{
				const uint32_t x = (composite.Width - 1) * sx / (k_Samples - 1);
				const uint32_t y = (composite.Height - 1) * sy / (k_Samples - 1);
				const glm::vec3 c = glm::vec3(composite.GetPixel(x, y));
				const glm::vec3 s = glm::vec3(simulated.GetPixel(x, y));
				const glm::vec3 expected = hdr10 ? ExpectedPq(c, 1.0f) : ExpectedScRgb(c, 1.0f);
				float error = 0.0f;
				if (hdr10)
				{
					error = CodeError(s, expected);
				}
				else
				{
					const glm::vec3 d = glm::abs(s - expected) / (glm::vec3(0.002f) + expected * 0.004f);
					error = (std::max)({ d.r, d.g, d.b });
				}
				lit += glm::any(glm::greaterThan(c, glm::vec3(0.0f))) ? 1 : 0;
				if (error > worst)
				{
					worst = error;
					worstComposite = c;
					worstSimulated = s;
					worstExpected = expected;
				}
			}
		}
		Check(lit > 0 && worst <= 1.0f, std::format("The simulated {} back buffer is the {} encoding of the composite read with it ({} of {} samples lit, worst {:.2f} at composite {}: {} vs {})",
			name, hdr10 ? "PQ" : "linear", lit, k_Samples * k_Samples, worst, Rgb(worstComposite), Rgb(worstSimulated), Rgb(worstExpected)));
	}

	void HdrOutputTest::QueuePostRead(Framebuffer* source, TexturePixels& into)
	{
		const std::weak_ptr<int> alive = m_Alive;
		++m_PostPending;
		source->GetAttachment(0)->ReadPixels([this, alive, &into](const TexturePixels& pixels)
		{
			if (alive.expired())
				return;
			into = pixels;
			--m_PostPending;
			TryCheckPost();
		});
	}

	void HdrOutputTest::TryCheckPost()
	{
		if (m_PostChecked || m_PostPending != 0 || m_PostFrame < PostFrameCount)
			return;
		m_PostChecked = true;
		CheckPost();
	}

	void HdrOutputTest::RunPostFrame(int index)
	{
		PostProcessStack& post = Renderer::GetPostProcessStack();
		Framebuffer* composite = Internal::HdrOutputAccess::GetComposite();
		Framebuffer* previous = Renderer::GetRenderTarget();

		PostProcessSettings settings = PostChain(index == PostClip ? ToneMapOperator::None : ToneMapOperator::Soft);
		if (index == PostFxaa)
			settings.AntiAliasing.Mode = AntiAliasingMode::FXAA;
		else if (index == PostMsaa)
		{
			settings.AntiAliasing.Mode = AntiAliasingMode::MSAA;
			settings.AntiAliasing.MsaaSamples = 4;
		}
		else if (index == PostLutIdentity || index == PostLutInvert)
		{
			settings.Grade.Enabled = true;
			settings.Grade.Lut = index == PostLutIdentity ? m_IdentityLut : m_InvertLut;
			settings.Grade.LutStrength = 1.0f;
		}

		Renderer::ResetRenderTarget();
		post.Begin(settings);
		Renderer::Draw(m_PostMaterial, 3);
		post.End();
		if (index == PostSoft)
		{
			m_SoftHeadroom = Internal::HdrOutputAccess::IsHeadroomUsedThisFrame();
			m_SoftDithered = post.GetStatistics().DitheredScenes;
		}
		else if (index == PostClip)
			m_ClipHeadroom = Internal::HdrOutputAccess::IsHeadroomUsedThisFrame();
		QueuePostRead(composite, m_PostPixels[index]);

		if (index == PostLutInvert)
		{
			Renderer::SetRenderTarget(m_LutTarget);
			post.Begin(settings);
			Renderer::Draw(m_PostMaterial, 3);
			post.End();
			QueuePostRead(m_LutTarget, m_LutOwnPixels);
		}
		Renderer::SetRenderTarget(previous);

		++m_PostFrame;
		TryCheckPost();
	}

	void HdrOutputTest::CheckPost()
	{
		bool sized = m_LutOwnPixels.Width == k_Width && m_LutOwnPixels.Height == k_Height;
		for (const TexturePixels& pixels : m_PostPixels)
			sized = sized && pixels.Width > k_Columns && pixels.Height > 0;
		Check(sized, "The post chain's composite frames and the SDR-branch target read back whole");
		if (!sized)
			return;

		const float encodedPeak = Internal::EncodedPeak(k_Peak, k_PaperWhite);
		const float expected = SoftCurve(3.0f, 0.8f, 4.0f, encodedPeak);
		const TexturePixels& soft = m_PostPixels[PostSoft];
		const glm::vec3 soft3 = CompositeColumn(soft, 0);
		const glm::vec3 soft05 = CompositeColumn(soft, 1);
		const float softError = Spread(soft3, glm::vec3(expected)) / expected;
		Check(softError <= 2e-3f && soft3.r > 1.0f,
			std::format("Tone = Soft into the composite maps 3.0 above 1.0 to the CPU's ToneMapSoftHdr ({} vs {:.4f}, relative error {:.5f})", Rgb(soft3), expected, softError));
		Check(Spread(soft05, glm::vec3(0.5f)) <= 1e-3f, std::format("Soft leaves 0.5, under the knee, at 0.5 as the SDR path does ({})", Rgb(soft05)));

		const glm::vec3 neighbour = CompositeColumn(soft, 0, 1);
		Check(m_SoftHeadroom && m_SoftDithered == 0 && neighbour == soft3,
			std::format("The Soft chain flags the HDR headroom used, counts no dithered scene for its RGBA16F target and leaves a flat patch's neighbours equal (flag {}, dithered {}, {} vs {})",
				m_SoftHeadroom, m_SoftDithered, Rgb(soft3), Rgb(neighbour)));

		const glm::vec3 clip3 = CompositeColumn(m_PostPixels[PostClip], 0);
		Check(Spread(clip3, glm::vec3(1.0f)) <= 1e-3f && !m_ClipHeadroom,
			std::format("Operator None into the composite clips 3.0 to exactly 1.0 and flags no headroom ({}, flag {})", Rgb(clip3), m_ClipHeadroom));

		const glm::vec3 fxaa3 = CompositeColumn(m_PostPixels[PostFxaa], 0);
		Check(fxaa3.r > 1.0f && Spread(fxaa3, soft3) <= 1e-2f,
			std::format("FXAA keeps the interior of the 3.0 patch above 1.0 and at its no-AA value ({} vs {})", Rgb(fxaa3), Rgb(soft3)));
		const glm::vec3 msaa3 = CompositeColumn(m_PostPixels[PostMsaa], 0);
		Check(msaa3.r > 1.0f && Spread(msaa3, soft3) <= 1e-2f,
			std::format("MSAA 4x keeps the interior of the 3.0 patch above 1.0 and at its no-AA value ({} vs {})", Rgb(msaa3), Rgb(soft3)));

		const TexturePixels& identity = m_PostPixels[PostLutIdentity];
		const float identityError = (std::max)(Spread(CompositeColumn(identity, 0), soft3), Spread(CompositeColumn(identity, 1), soft05));
		Check(identityError <= 2e-3f, std::format("An identity LUT at strength 1 leaves the Soft 3.0 and 0.5 patches as they were (worst difference {:.5f})", identityError));

		const glm::vec3 invertComposite = CompositeColumn(m_PostPixels[PostLutInvert], 2);
		const glm::vec3 invertOwn = glm::vec3(m_LutOwnPixels.GetPixel(2 * k_ColumnWidth + k_ColumnWidth / 2, k_Height / 2));
		Check(Spread(invertComposite, invertOwn) <= 2e-3f && Spread(invertComposite, glm::vec3(0.7f)) <= 1e-2f,
			std::format("An inverted LUT on 0.3 gives the composite the same value as the SDR branch into an RGBA16F target (composite {}, SDR branch {}, expected about 0.7)",
				Rgb(invertComposite), Rgb(invertOwn)));

		m_PostSummary = std::format("Soft 3.0 -> {:.4f} (CPU {:.4f}), 0.5 -> {:.4f}; None 3.0 -> {:.4f}; FXAA {:.4f}, MSAA {:.4f}; inverted LUT 0.3 -> {:.4f} (SDR branch {:.4f})",
			soft3.r, expected, soft05.r, clip3.r, fxaa3.r, msaa3.r, invertComposite.r, invertOwn.r);
	}

	void HdrOutputTest::Step()
	{
		using Internal::HdrOutputAccess;
		using Internal::HdrOutputFormat;
		using Internal::RendererBackend;

		Framebuffer* composite = HdrOutputAccess::GetComposite();
		Framebuffer* backBuffer = RendererBackend::GetSwapChainBackBuffer();
		const uint64_t generation = HdrOutputAccess::GetGeneration();
		const HdrOutputFormat format = HdrOutputAccess::GetActiveFormat();

		switch (m_Stage)
		{
			case 0:
				RunMathsChecks();
				Check(!composite && format == HdrOutputFormat::Sdr && Renderer::GetSwapChainFramebuffer() == backBuffer && backBuffer,
					"With no simulation there is no composite and the screen target is the back buffer");
				m_Generation = generation;
				HdrOutputAccess::SetDither(false);
				HdrOutputAccess::Simulate(Simulation(HdrOutputFormat::Hdr10));
				break;
			case 1:
			{
				const bool made = composite && composite != backBuffer && Renderer::GetSwapChainFramebuffer() == composite
					&& composite->GetAttachment(0)->GetParams().Format == TextureFormat::RGBA16F
					&& composite->GetWidth() == backBuffer->GetWidth() && composite->GetHeight() == backBuffer->GetHeight();
				Check(made && format == HdrOutputFormat::Hdr10, std::format("Simulated HDR10 on the next frame makes an RGBA16F composite the size of the back buffer the screen target ({})", FormatName(format)));
				Check(RendererBackend::IsSwapChainFramebuffer(composite) && RendererBackend::GetSwapChainColorFormat() == TextureFormat::RGBA16F,
					"The composite counts as the swap chain's framebuffer and its RGBA16F as the swap chain's colour format");
				Check(generation > m_Generation && HdrOutputAccess::GetSimulatedBackBuffer() != nullptr,
					std::format("Making the composite bumps the HDR generation ({} to {}) and adds the simulated back buffer", m_Generation, generation));
				m_Hdr10Composite = composite;
				m_Generation = generation;
				ReadSeamAfterFrame(SeamHdr10);
				HdrOutputAccess::Simulate(Simulation(HdrOutputFormat::ScRgb));
				break;
			}
			case 2:
				Check(format == HdrOutputFormat::ScRgb && composite == m_Hdr10Composite && generation == m_Generation,
					std::format("Switching to scRGB keeps the composite and the generation ({}, generation {})", FormatName(format), generation));
				ReadSeamAfterFrame(SeamScRgb);
				break;
			case 3:
				HdrOutputAccess::Simulate(std::nullopt);
				break;
			case 4:
			{
				const Internal::SwapChain* swapChain = RendererBackend::GetSwapChain();
				Check(!composite && !HdrOutputAccess::GetSimulatedBackBuffer() && format == HdrOutputFormat::Sdr && generation > m_Generation
					&& Renderer::GetSwapChainFramebuffer() == backBuffer
					&& swapChain && RendererBackend::GetSwapChainColorFormat() == swapChain->GetColorFormat(),
					std::format("Simulation off frees the composite and the simulated back buffer, bumps the generation ({} to {}) and gives the screen back to the back buffer",
						m_Generation, generation));
				HdrOutputAccess::Simulate(Simulation(HdrOutputFormat::Hdr10));
				break;
			}
			case 5:
				m_Simulation = format == HdrOutputFormat::Hdr10 && composite ? 1 : -1;
				HdrOutputAccess::Simulate(Simulation(HdrOutputFormat::ScRgb));
				break;
			case 6:
				m_Simulation = m_Simulation == 1 && format == HdrOutputFormat::ScRgb && composite ? 2 : -1;
				HdrOutputAccess::Simulate(std::nullopt);
				break;
			case 7:
				Check(m_Simulation == 2 && format == HdrOutputFormat::Sdr && !composite,
					"Off, HDR10, scRGB and Off on consecutive frames each take effect on the next frame");
				HdrOutputAccess::Simulate(Simulation(HdrOutputFormat::Hdr10));
				m_Simulation = 0;
				break;
			case 8:
				if (m_PostFrame < PostFrameCount)
					return;
				break;
			case 9:
			{
				const bool done = m_Pending == 0 && m_Pixels[Source].Width > 0 && m_RedirectBrightest >= 0.0f
					&& m_SeamPending[SeamHdr10] == 0 && m_Composite[SeamHdr10].Width > 0
					&& m_SeamPending[SeamScRgb] == 0 && m_Composite[SeamScRgb].Width > 0 && m_PostChecked;
				if (!done && ++m_WaitFrames < 120)
					return;
				Check(done, std::format("The maths, both seam and the post chain readbacks complete (waited {} frames)", m_WaitFrames));
				HdrOutputAccess::Simulate(std::nullopt);
				HdrOutputAccess::SetDither(true);
				const HdrOutputStatus status = Renderer::GetHdrOutputStatus();
				m_StatusRoundTrip = !status.DisplayHdr && status.DisplayPeakNits == 0.0f && status.DisplaySdrWhiteNits == 0.0f;
				if (m_StatusRoundTrip)
				{
					Window& window = Application::Get().GetWindow();
					m_LaunchHdr = window.GetHdrOutput();
					window.SetHdrOutput({ .Mode = HdrOutputMode::Auto });
				}
				break;
			}
			case 10:
				if (m_StatusRoundTrip)
					Application::Get().GetWindow().SetHdrOutput(m_LaunchHdr);
				m_WaitFrames = 0;
				break;
			case 11:
			{
				if (!m_StatusRoundTrip)
					break;
				if (++m_WaitFrames < 4)
					return;
				m_StatusRoundTrip = false;
				const HdrOutputStatus status = Renderer::GetHdrOutputStatus();
				Check(!status.DisplayHdr && status.DisplayPeakNits == 0.0f && status.DisplaySdrWhiteNits == 0.0f && status.Active == HdrOutputMode::Off,
					std::format("Auto then Off leaves no display fields behind (HDR {}, peak {:.0f}, SDR white {:.0f}, active {})",
						status.DisplayHdr, status.DisplayPeakNits, status.DisplaySdrWhiteNits, ToString(status.Active)));
				break;
			}
			default:
				return;
		}
		++m_Stage;
	}

	void HdrOutputTest::Update(float deltaTime)
	{
		if (!Renderer::IsFrameSkipped())
			Step();

		Renderer::Draw(m_PatchMaterial, 3);

		if (m_Stage == 8 && m_PostFrame < PostFrameCount && !Renderer::IsFrameSkipped() && Internal::HdrOutputAccess::GetComposite())
			RunPostFrame(m_PostFrame);

		if (m_Stage == 2 && !m_RedirectRead)
		{
			Framebuffer* composite = Internal::HdrOutputAccess::GetComposite();
			if (!composite)
				return;
			m_RedirectRead = true;
			Framebuffer* previous = Renderer::GetRenderTarget();
			Renderer::ResetRenderTarget();
			Renderer::Draw(m_PatchMaterial, 3);
			Renderer::SetRenderTarget(previous);
			const std::weak_ptr<int> alive = m_Alive;
			composite->GetAttachment(0)->ReadPixels([this, alive](const TexturePixels& pixels)
			{
				if (alive.expired())
					return;
				float brightest = 0.0f;
				for (uint32_t y = 0; y < pixels.Height; ++y)
					for (uint32_t x = 0; x < pixels.Width; ++x)
						brightest = (std::max)(brightest, pixels.GetPixel(x, y).r);
				m_RedirectBrightest = brightest;
				Check(brightest > 1.9f && brightest < 2.1f,
					std::format("Patches drawn to the screen target land in the composite, 2.0 unclipped (brightest red {:.3f})", brightest));
			});
		}
	}

	void HdrOutputTest::Cleanup()
	{
		m_Alive.reset();
		if (m_StatusRoundTrip)
			Application::Get().GetWindow().SetHdrOutput(m_LaunchHdr);
		m_StatusRoundTrip = false;
		Internal::HdrOutputAccess::Simulate(std::nullopt);
		Internal::HdrOutputAccess::SetDither(true);
		m_Pass.reset();
		for (Framebuffer*& target : m_Targets)
			DestroyAndDelete(target);
		for (TexturePixels& pixels : m_Pixels)
			pixels = {};
		m_Composite = {};
		m_Simulated = {};
		m_Hdr10Composite = nullptr;
		m_LutOwnPixels = {};
		for (TexturePixels& pixels : m_PostPixels)
			pixels = {};
		DestroyAndDelete(m_LutTarget);
		DestroyAndDelete(m_IdentityLut);
		DestroyAndDelete(m_InvertLut);
		DestroyAndDelete(m_PostMaterial);
		DestroyAndDelete(m_PatchMaterial);
		DestroyAndDelete(m_PatchShader);
		m_Checks.clear();
	}

	void HdrOutputTest::Resize(uint32_t width, uint32_t height)
	{
		m_AspectRatio = static_cast<float>(width) / static_cast<float>(height);
	}

	void HdrOutputTest::ImGuiRender()
	{
		if (m_Stage >= 12)
		{
			const char* modes[] = { "Off", "Simulated HDR10", "Simulated scRGB" };
			if (ImGui::Combo("Output", &m_Simulation, modes, 3))
			{
				if (m_Simulation == 0)
					Internal::HdrOutputAccess::Simulate(std::nullopt);
				else
					Internal::HdrOutputAccess::Simulate(Simulation(m_Simulation == 1 ? Internal::HdrOutputFormat::Hdr10 : Internal::HdrOutputFormat::ScRgb));
			}
		}
		const Internal::HdrNits nits = Internal::HdrOutputAccess::GetNits();
		ImGui::Text("Active: %s, paper white %.0f nits, peak %.0f nits", FormatName(Internal::HdrOutputAccess::GetActiveFormat()), nits.PaperWhite, nits.Peak);
		ImGui::TextWrapped("Patches: white 1.0, grey 0.5, red, 2.0, black. Simulated output shows the composite clipped to SDR.");
		if (!m_PostSummary.empty())
			ImGui::TextWrapped("Post chain: %s", m_PostSummary.c_str());

		GraphicsTest::ImGuiRender();
	}

}
