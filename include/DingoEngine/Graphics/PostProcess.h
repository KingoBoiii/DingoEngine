#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>

namespace Dingo
{

	class Framebuffer;
	class Texture;
	struct Fog;

	namespace Internal { struct PostProcessAccess; }

	/// What happens to light past 1.0. The engine stays display-referred: textures, lights and the
	/// lit shader mean what they always did, and every operator but Soft is for a game re-tuned to
	/// it.
	enum class ToneMapOperator
	{
		None,    ///< Clips at 1.0, as without the post chain.
		/// Identity up to Knee, then rolls off to 1.0 at WhitePoint, on the max channel so hue
		/// holds.
		Soft,
		ACES,    ///< A filmic toe and shoulder (Narkowicz's fit); shifts every value.
		/// Khronos PBR Neutral: a small offset darkens the darks, then compresses near 1.
		Neutral
	};

	/// How the HDR scene is brought to the display range at PostProcessStack::End.
	struct ToneMapSettings
	{
		/// The curve; Soft is the default and leaves everything under Knee as it was.
		ToneMapOperator Operator = ToneMapOperator::Soft;
		/// In stops, applied before the curve: colour x 2^Exposure. Clamped to -20..20.
		float Exposure = 0.0f;
		/// Soft: values whose brightest channel is at most Knee pass unchanged. Clamped to
		/// 0..0.999.
		float Knee = 0.8f;
		/// Soft: the brightest channel reaching this maps to exactly 1.0, and anything brighter
		/// too.
		float WhitePoint = 4.0f;
	};

	/// A glow around light brighter than Threshold, added to the scene before the tone curve: the
	/// dual-filter bloom of Jimenez's "Next Generation Post Processing in Call of Duty: Advanced
	/// Warfare", six levels down from half resolution and back up. With the default threshold only
	/// what would have clipped blooms, so a scene inside 0..1 gains nothing; lit materials'
	/// EmissiveStrength past 1 is what it is for.
	struct BloomSettings
	{
		bool Enabled = false; ///< Off by default; with an Intensity of 0 or less nothing blooms.
		/// How much of the glow is added.
		float Intensity = 0.5f;
		/// The brightest channel must pass this before anything blooms...
		float Threshold = 1.0f;
		/// ...and the glow grows in smoothly over this much more (in the same units), so a light
		/// brightening past the threshold doesn't switch its glow on.
		float Knee = 0.1f;
		/// The spread of each level's upsample, in its source's texels: 1 is the paper's tent.
		float Radius = 1.0f;
	};

	/// A look applied to the exposed HDR colour just before the tone curve: white balance, then
	/// lift/gamma/gain, contrast and saturation, in that order; an optional 3D LUT then applies
	/// after the curve. The scene target holds display-referred (sRGB-encoded) values, so these are
	/// artistic controls on those values, not physical ones: Temperature is not a Kelvin shift. Needs
	/// PostProcessSettings::Enabled; ignored without it. Every value is clamped to its range when the
	/// frame is drawn (the stored value is untouched), and a non-finite one falls back to its neutral
	/// value. Off, or on with every field neutral and no Lut, the output is exactly what it was without
	/// this setting. To fade between two looks, lerp the fields.
	/// PostProcessStack::Statistics::ColourGradedScenes counts the scenes it changed.
	struct ColourGradeSettings
	{
		bool Enabled = false; ///< Off by default; the output is then exactly what it was without this setting.
		/// -1 cool (blue) to +1 warm (orange); 0 is neutral. The gains keep a grey's Rec.709 luma.
		float Temperature = 0.0f;
		/// -1 green to +1 magenta; 0 is neutral. The gains keep a grey's Rec.709 luma.
		float Tint = 0.0f;
		/// 0.5 to 2, 1 neutral: values move away from (above 1) or toward (below 1) mid grey, the
		/// encoded 0.46 that is linear 0.18, which stays where it is.
		float Contrast = 1.0f;
		/// 0 (grey) to 2, 1 neutral: the distance of each channel from the Rec.709 luma.
		float Saturation = 1.0f;
		/// -0.5 to 0.5 a channel, 0 neutral: added to the darks, fading to nothing at 1.
		glm::vec3 Lift = glm::vec3(0.0f);
		/// 0.2 to 5 a channel, 1 neutral: above 1 brightens the mid-tones, below 1 darkens them;
		/// 0 and 1 stay where they are. Values past 1 are raised to 1/Gamma too, so below 1 it also
		/// pushes highlights up.
		glm::vec3 Gamma = glm::vec3(1.0f);
		/// 0 to 4 a channel, 1 neutral: multiplies the colour before the tone curve, so light it
		/// pushes past 1 rolls off along the curve rather than clipping.
		glm::vec3 Gain = glm::vec3(1.0f);
		/// An artist 3D LUT (Texture::CreateColourLutFromFile), sampled after the tone curve on the
		/// display-referred 0..1 colour; nullptr for none. Not owned: it must stay alive until End of
		/// every frame whose Begin had it set. A texture that isn't a cubic RGBA16F Texture3D of 2 to 64
		/// texels a side is ignored, with one warning. Only mip 0 is sampled.
		Texture* Lut = nullptr;
		/// 0 to 1: how much of the LUT's result replaces the tone-mapped colour; 0 is no LUT.
		float LutStrength = 1.0f;
	};

	/// Noise added just before the tone-mapped image is rounded to 8 bits, so smooth gradients (sky,
	/// fog, vignettes) show fine grain instead of bands. A static pattern keyed on the output pixel:
	/// the same settings give the same bytes every frame. Pure black and pure white stay exact.
	/// Applied by the tone map, so it needs PostProcessSettings::Enabled; skipped when the tone map
	/// writes a floating-point target (nothing to hide) or an sRGB swap chain (its dark steps are
	/// far finer than one 8-bit step). With FXAA on the tone map writes an 8-bit intermediate, so it
	/// always dithers. PostProcessStack::Statistics::DitheredScenes counts the scenes
	/// it was applied to.
	struct DitherSettings
	{
		bool Enabled = false; ///< Off by default; the output is then exactly what it was without this setting.
		/// Peak noise in 8-bit steps, clamped to 0..2; 1 is the usual amount, 0 adds none, and grain
		/// starts to show past about 1.5.
		float Strength = 1.0f;
	};

	/// Measures the HDR scene on the GPU every frame and adapts an exposure toward it over time, the
	/// way an eye adjusts walking from a dark room into sunlight: a 256-bin histogram of the scene's
	/// luma, with the darkest and brightest fractions left out, steered so the average lands on Key.
	/// Everything here is in encoded units: the scene target holds sRGB-encoded values, so one
	/// stop here is about 2.4 linear stops. Needs PostProcessSettings::Enabled; ignored without
	/// it. Each Begin of a frame keeps its own adapted value, and the first frame a view uses it
	/// starts at the measured exposure rather than fading in. Every value is clamped on read and
	/// a non-finite one falls back to its default.
	struct AutoExposureSettings
	{
		bool Enabled = false; ///< Off by default; the frame is then exactly as without this setting.
		/// The darkest luma the histogram resolves, in stops of encoded luma (0 = display white);
		/// anything darker counts as black and is left out.
		float MinLuminanceEV = -8.0f;
		/// The brightest luma the histogram resolves; brighter pixels count in its top bin. At least
		/// 1 stop above MinLuminanceEV.
		float MaxLuminanceEV = 5.0f;
		/// The fraction of the measured pixels, darkest first, left out of the average: 0..1.
		float LowPercentile = 0.10f;
		/// Where the brightest pixels start being left out: 0..1. Less than 0.01 above
		/// LowPercentile, the average is taken over a 0.01-wide window around their midpoint.
		float HighPercentile = 0.90f;
		/// 0 weighs every pixel the same; up to 1 weighs the centre of the view more.
		float CentreWeight = 0.0f;
		/// The average encoded luma the exposed scene is steered to: 0.46 is mid grey (0.18
		/// linear). Clamped to 0.0001..64.
		float Key = 0.46f;
		/// The lowest automatic exposure, in stops: how far a bright scene is darkened. Clamped
		/// to -20..20.
		float MinExposure = -1.5f;
		/// The highest automatic exposure, in stops: how far a dark scene is brightened. Clamped
		/// to MinExposure..20.
		float MaxExposure = 3.0f;
		/// How fast the exposure falls toward a brighter scene, per second: 3 settles most of the
		/// way in a third of a second. Clamped to 0.01..1000.
		float AdaptToBrightSpeed = 3.0f;
		/// How fast the exposure rises toward a darker scene, per second. Clamped to 0.01..1000.
		float AdaptToDarkSpeed = 1.0f;
	};

	/// Darkens creases, corners and the ground under things, from the scene's depth: Scalable
	/// Ambient Obscurance (McGuire, Mara and Luebke 2012), 12 taps a pixel and a depth-aware blur.
	/// It multiplies the whole HDR colour after the opaque 3D pass, since a forward renderer can't
	/// tell ambient light from direct. Needs the camera's projection: PostProcessStack::Begin's
	/// second overload (the SceneRenderer passes it).
	struct AmbientOcclusionSettings
	{
		bool Enabled = false; ///< Off by default.
		/// How far around a point occluders count, in world units.
		float Radius = 0.5f;
		/// How dark a fully closed corner gets.
		float Intensity = 1.0f;
		/// The result is raised to this power: higher keeps open surfaces lighter and darkens
		/// corners more.
		float Power = 1.5f;
		/// Ignores occluders this far in front of the surface along its normal, in world units, so
		/// a flat surface doesn't occlude itself.
		float Bias = 0.02f;
		/// Works at half the scene's width and height: a quarter of the cost, slightly softer
		/// edges.
		bool HalfResolution = true;
	};

	/// How the 3D pass is anti-aliased.
	enum class AntiAliasingMode
	{
		None, ///< No anti-aliasing: the frame is exactly as without it.
		/// Fast approximate anti-aliasing, a screen-space pass over the finished 8-bit image: it
		/// smooths geometry edges and high-contrast detail alike, and leaves every pixel away from
		/// an edge exactly as it was.
		FXAA,
		/// Multisample anti-aliasing: the 3D pass is rasterised with AntiAliasingSettings::MsaaSamples
		/// coverage samples a pixel, so only geometry edges are smoothed, and resolved at End. With
		/// the HDR chain the resolve weighs each sample by 1 / (1 + luma) before the tone map, so a
		/// bright edge doesn't alias; with the chain off it is the hardware's exact average.
		/// Everything it needs is cached per output size, at several times the scene target's
		/// memory. If the device can't do the count for the scene's formats, the nearest one it can
		/// is used, with one warning; if it can do none, the frame is not anti-aliased.
		MSAA
	};

	/// FXAA's cost against reach: how many steps it walks along an edge to find its ends, and how
	/// low a contrast still counts as an edge.
	enum class FxaaQuality
	{
		Low,    ///< Shortest edge search, the coarsest threshold: the cheapest.
		Medium, ///< A balance for most scenes.
		High    ///< Longest edge search, the finest threshold: catches long shallow edges and faint detail.
	};

	/// Anti-aliasing for the 3D pass, taken by PostProcessSettings::AntiAliasing. It works with the
	/// HDR post chain off (PostProcessSettings::Enabled false): the 3D pass then draws into a scene
	/// target in the render target's own colour format and is filtered into the render target, so
	/// away from edges the frame equals the one without it (see PostProcessStack for the one
	/// exception, an sRGB swap chain). With the chain on, the tone map is written to an 8-bit
	/// image first, so the output is clamped to 0..1 even for a floating-point render target, and
	/// PostProcessSettings::Dither then applies to that image. Alone it leaves Dither ignored, so
	/// pixels away from edges stay exact.
	struct AntiAliasingSettings
	{
		AntiAliasingMode Mode = AntiAliasingMode::None; ///< Off by default.
		FxaaQuality Fxaa = FxaaQuality::Medium; ///< Used by AntiAliasingMode::FXAA.
		/// Used by AntiAliasingMode::MSAA: the samples a pixel, clamped to 2..8 and rounded to the
		/// nearest count the device supports for the scene formats, with one warning when that
		/// differs. A device with none draws the frame without MSAA.
		/// PostProcessStack::Statistics::MsaaSamples reports what was used.
		uint32_t MsaaSamples = 4;
	};

	/// Everything PostProcessStack::Begin takes; read when Begin runs, not afterwards.
	struct PostProcessSettings
	{
		/// Off, the HDR chain (bloom, ambient occlusion, tone mapping) doesn't run and the 3D pass
		/// draws straight into its target, exactly as without the post chain, unless AntiAliasing
		/// asks for a scene target.
		bool Enabled = false;
		ToneMapSettings Tone; ///< Applied last, at End.
		BloomSettings Bloom; ///< Added to the scene before the tone curve.
		AmbientOcclusionSettings AmbientOcclusion; ///< Applied to the opaque 3D colour.
		/// FXAA is applied last, to the 8-bit image (after the tone map when Enabled); MSAA is the
		/// 3D pass's own rasterisation, resolved before bloom and the tone map. It takes effect on
		/// its own, with Enabled false, but then without ambient occlusion, bloom, raymarched fog
		/// volumes or soft particles: those need the HDR chain.
		AntiAliasingSettings AntiAliasing;
		/// Applied by the tone map, last before its 8-bit write, so FXAA runs on the dithered
		/// image. Ignored with Enabled false: anti-aliasing alone never rounds from float.
		DitherSettings Dither;
		/// Measured after ambient occlusion and the MSAA resolve, before bloom.
		AutoExposureSettings AutoExposure;
		/// Applied by the tone map to the exposed colour, bloom included, just before the tone curve.
		/// Auto exposure measures the scene before it, so a grade never moves the exposure.
		ColourGradeSettings Grade;
	};

	/// The 3D pass's post chain. Begin redirects the draws that follow into a scene target (RGBA16F
	/// colour and a sampleable depth, the size of the render target that was current, or of its
	/// Renderer::SetViewport rectangle when one is set); End tone-maps it into that target (within
	/// that rectangle) and makes both current again. 2D drawn afterwards goes on top untouched: the
	/// HUD is never tone mapped or anti-aliased.
	///
	/// With PostProcessSettings::Enabled false and an AntiAliasing mode set, the scene target has
	/// the render target's colour format instead (RGBA8_UNORM for the swap chain) and End filters it
	/// into the render target: the 8-bit result is exact away from edges, except that Vulkan may
	/// give the swap chain an sRGB surface, where dark tones can differ by several 8-bit steps.
	/// With both on, the tone map goes into an 8-bit intermediate and the filter runs on that.
	///
	/// AntiAliasingMode::MSAA makes the scene target multisampled instead: End resolves it before
	/// bloom and the tone map with a luma-weighted average, so a very bright edge doesn't turn into
	/// a hard step after tone mapping; without the chain it uses the hardware resolve into the
	/// render target, exact away from edges. Memory is the scene target's times the sample count.
	///
	/// @code PostProcessStack& post = Renderer::GetPostProcessStack(); post.Begin(settings);
	/// renderer3D.BeginScene(camera); renderer3D.Clear(...); ...; renderer3D.EndScene();
	/// post.End(); @endcode
	///
	/// SceneRenderer does this for a camera entity with a PostProcessComponent. Blending in RGBA16F
	/// differs from 8-bit by rounding, so ToneMapOperator::None comes within 1/255 of the frame
	/// with the chain off, not exactly to it. A Begin with neither Enabled nor an anti-aliasing mode,
	/// or one while the frame renders nothing, changes nothing, and its End does nothing either.
	class PostProcessStack
	{
	public:
		/// Creates an idle stack with no GPU objects yet; the engine's one lives behind
		/// Renderer::GetPostProcessStack.
		PostProcessStack();
		/// Frees the cached scene targets and passes.
		~PostProcessStack();
		/// Not copyable: it owns GPU targets.
		///@{
		PostProcessStack(const PostProcessStack&) = delete;
		PostProcessStack& operator=(const PostProcessStack&) = delete;
		///@}

		/// Starts the chain: later draws go into a scene target until End. Copies settings, so
		/// changing them afterwards waits for the next Begin. A Begin before the previous End is
		/// ignored (warned once). Takes effect only when settings.Enabled is true or an
		/// anti-aliasing mode is set, and the frame renders.
		void Begin(const PostProcessSettings& settings);
		/// With the camera's projection, which ambient occlusion needs to rebuild positions from
		/// depth; without it AO is skipped (warned once).
		void Begin(const PostProcessSettings& settings, const glm::mat4& projection);
		/// With the chain on, applies ambient occlusion and bloom and tone-maps the scene target; then,
		/// with an anti-aliasing mode set, filters it (the only pass when the chain is off). The
		/// result goes into the render target that was current at Begin, and that target and
		/// viewport are made current again. Does nothing when the matching Begin changed nothing.
		void End();

		/// Snaps the auto exposure (PostProcessSettings::AutoExposure) of the next Begin to the
		/// exposure measured in that frame, instead of adapting toward it: use it at a camera cut or
		/// a teleport, right before that view's Begin. Only that one Begin takes it, whether or not
		/// it runs the HDR chain; a view seen for the first time snaps on its own. SceneRenderer
		/// calls it for PostProcessComponent::ResetAutoExposure.
		void ResetAutoExposure();

		/// Applies ambient occlusion to what has been drawn into the scene target so far, once per
		/// Begin; End applies it if nothing has. Call it before drawing what AO must not darken,
		/// such as particles or a translucent pass. Does nothing while inactive or with AO
		/// disabled.
		void ApplyAmbientOcclusion();
		/// The fog the 3D pass drew the scene target with, so ambient occlusion fades with it as
		/// the lit shader fades a surface into the fog: a wholly fogged pixel keeps none.
		/// Renderer3D::EndScene sets it for a fogged scene drawn into the scene target (a
		/// perspective camera's); Begin clears it, and so do FogMode::None and a fog
		/// Renderer3D::SetFog would reject. It takes effect only if AO hasn't been applied yet in
		/// this Begin: a scene drawn before the fogged one whose translucent pass or particles
		/// applied it leaves the fogged pixels unfaded.
		void SetAmbientOcclusionFog(const Fog& fog);
		/// The scene target's depth so far, copied into an R32F texture (once per Begin), for a
		/// pass that reads depth while drawing into the scene target with that depth bound: soft
		/// particles. Null while inactive. The stack owns the texture; never delete it.
		Texture* CopySceneDepth();

		/// Between a Begin that took effect and its End.
		bool IsActive() const;
		/// The scene target the 3D pass draws into while active, else null; the stack owns it. It is
		/// RGBA16F with the chain enabled and in the render target's colour format for
		/// anti-aliasing alone. Under AntiAliasingMode::MSAA its attachments are multisampled: draw
		/// into it, but it can't be sampled, read back or bound as a texture (use CopySceneDepth for
		/// the depth).
		Framebuffer* GetSceneTarget() const;

		/// Counters for the debug window.
		struct Statistics
		{
			/// Begin/End pairs that ran the chain in the last frame that ran one.
			uint32_t Scenes = 0;
			uint32_t Width = 0; ///< The last scene target's width in pixels.
			uint32_t Height = 0; ///< The last scene target's height in pixels.
			/// Cached targets, one per Begin of a frame (at each output size).
			uint32_t SceneTargets = 0;
			/// GPU memory of every cached target, bloom levels, AO targets and 8-bit intermediates included.
			uint64_t TargetBytes = 0;
			uint32_t BloomScenes = 0; ///< Of Scenes, the ones that bloomed.
			uint32_t AmbientOcclusionScenes = 0; ///< Of Scenes, the ones with ambient occlusion.
			uint32_t AntiAliasedScenes = 0; ///< Of Scenes, the ones that were anti-aliased.
			/// Of Scenes, the ones whose tone map added dither noise: not those with it off, nor
			/// those whose destination made it skip (floating point, sRGB).
			uint32_t DitheredScenes = 0;
			/// Of Scenes, the ones whose exposure was measured and adapted (AutoExposureSettings).
			uint32_t AutoExposureScenes = 0;
			/// Of Scenes, the ones whose tone map applied a colour grade or a LUT: not those with it
			/// off, nor those whose every field was neutral with no LUT.
			uint32_t ColourGradedScenes = 0;
			/// The texels a side of the LUT the last scene sampled (ColourGradeSettings::Lut), 0 for none.
			uint32_t LutSize = 0;
			/// GPU memory of that LUT, every mip, 0 for none. The caller owns it, so TargetBytes leaves it out.
			uint64_t LutBytes = 0;
			/// The last scene's anti-aliasing mode, None before any ran.
			AntiAliasingMode AntiAliasing = AntiAliasingMode::None;
			/// The samples a pixel the last scene used: 1 unless it was multisampled, and then the count
			/// picked after the device's limits, which may differ from the one asked for.
			uint32_t MsaaSamples = 1;
			bool HdrScene = true; ///< Whether the last scene target was RGBA16F (the chain) and not the caller's format.
		};
		/// The counters, updated by Begin and End; the reference stays valid for the stack's life.
		const Statistics& GetStatistics() const;

	private:
		// Frees the cached targets and passes; Renderer::Destroy calls it.
		void Shutdown();
		friend class Renderer;
		friend struct Internal::PostProcessAccess;

		struct Data;
		std::unique_ptr<Data> m_Data;
	};

}
