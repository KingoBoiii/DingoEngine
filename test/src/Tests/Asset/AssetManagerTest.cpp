#include "AssetManagerTest.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <memory>

namespace Dingo
{

	void AssetManagerTest::Initialize()
	{
		Renderer2DTest::Initialize();

		AssetManager& assets = Application::Get().GetAssetManager();
		m_Checks.clear();
		m_AsyncChecksDone = false;

		m_SyncTexture = assets.Load("textures/container.jpg");
		Check(IsValidAssetHandle(m_SyncTexture), "sync Load returns a valid handle");
		Check(assets.IsReady(m_SyncTexture), "sync Load is Ready immediately");
		Check(assets.GetTexture(m_SyncTexture) != nullptr, "GetTexture returns the loaded texture");
		Check(assets.Load("textures/container.jpg") == m_SyncTexture, "re-Load dedups to the same handle");
		Check(assets.Get<Texture>(m_SyncTexture) == assets.GetTexture(m_SyncTexture), "Get<Texture> matches GetTexture");
		Check(assets.FindByPath("textures/container.jpg") == m_SyncTexture, "FindByPath resolves the handle");
#ifdef DE_PLATFORM_WINDOWS
		Check(assets.FindByPath("Textures/Container.JPG") == m_SyncTexture, "FindByPath ignores path casing");
#else
		Check(assets.FindByPath("Textures/Container.JPG") == k_InvalidAsset, "FindByPath keeps path casing on a case-sensitive filesystem");
#endif
		Check(assets.FindByPath(assets.ResolvePath("textures/container.jpg")) == m_SyncTexture, "FindByPath folds an absolute path under the root");
		Check(assets.GetShader(m_SyncTexture) == nullptr, "typed Get of the wrong type returns nullptr");

		// A material's cached pass compares its textures' generations at bind time, which is how it
		// notices a texture the heap put at a freed one's address.
		{
			std::vector<uint32_t> generations;
			uint32_t reusedAddress = 0;
			uintptr_t previous = 0;
			for (int i = 0; i < 8; ++i)
			{
				const Texture* texture = assets.GetTexture(m_SyncTexture);
				if (!texture)
					break;
				reusedAddress += reinterpret_cast<uintptr_t>(texture) == previous;
				previous = reinterpret_cast<uintptr_t>(texture);
				generations.push_back(texture->GetGeneration());
				assets.Unload(m_SyncTexture);
				assets.Load("textures/container.jpg");
			}
			std::vector<uint32_t> sorted = generations;
			std::sort(sorted.begin(), sorted.end());
			Check(generations.size() == 8 && std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end(),
				std::format("a texture loaded after an Unload never shares a generation with the freed one ({} of 7 at its address)", reusedAddress));
		}

		m_SyncShader = assets.Load("shaders/asset_test.glsl");
		Check(assets.IsReady(m_SyncShader) && assets.GetShader(m_SyncShader) != nullptr, "file-based shader loads through the manager");

		m_FailedTexture = assets.Load("textures/does_not_exist.png");
		Check(IsValidAssetHandle(m_FailedTexture), "failed Load keeps the registration");
		Check(assets.GetState(m_FailedTexture) == AssetState::Failed, "failed Load ends in State Failed");
		Check(assets.GetTexture(m_FailedTexture) == nullptr, "failed Load Get returns nullptr");

		Check(!IsValidAssetHandle(assets.Import("data/unknown.xyz")), "unknown extension refuses Import");

		// fonts/Inter-Regular.ttf exists under the asset root but not under the working directory.
		Font* rawFont = Font::Create("fonts/Inter-Regular.ttf");
		Check(rawFont != nullptr && rawFont->IsValid(), "raw Font::Create resolves a root-relative path like the manager");
		DestroyAndDelete(rawFont);

		CheckModelLoading();

		m_AsyncTexture = assets.LoadAsync("textures/hd2.png");
		m_AsyncModel = assets.LoadAsync("models/Duck/Duck.gltf");
		m_AsyncFont = assets.LoadAsync("fonts/Inter-Regular.ttf");
		m_AsyncClip = assets.LoadAsync("audio/beep.wav");
		m_AsyncLut = assets.LoadAsync("lut/identity17.cube");
		Check(assets.GetState(m_AsyncLut) == AssetState::Loading, "LoadAsync hands a .cube colour LUT to the loader thread");
		Check(IsValidAssetHandle(m_AsyncTexture) && IsValidAssetHandle(m_AsyncModel)
			&& IsValidAssetHandle(m_AsyncFont) && IsValidAssetHandle(m_AsyncClip),
			"LoadAsync returns valid handles");
		Check(assets.GetPendingCount() > 0, "LoadAsync reports pending work");

		// Nothing has pumped Update() yet, so the async texture is still decoding: Reload must
		// leave the request alone rather than cancel it and discard the finished decode.
		const uint32_t pendingBeforeReload = assets.GetPendingCount();
		const bool reloadedInFlight = assets.Reload(m_AsyncTexture);
		Check(reloadedInFlight == assets.IsReady(m_AsyncTexture)
			&& assets.GetState(m_AsyncTexture) == AssetState::Loading
			&& assets.GetPendingCount() == pendingBeforeReload,
			"Reload on an in-flight async load is a no-op");
	}

	void AssetManagerTest::CheckModelLoading()
	{
		AssetManager& assets = Application::Get().GetAssetManager();

		{
			std::unique_ptr<Model> external(Model::LoadFromFile("models/Duck/Duck.gltf"));
			std::unique_ptr<Model> embedded(Model::LoadFromFile("models/Duck/DuckEmbedded.glb"));
			const Texture* externalImage = external && external->GetSubMeshCount() > 0 ? external->GetSubMeshes()[0].DiffuseTexture : nullptr;
			Texture* embeddedImage = embedded && embedded->GetSubMeshCount() > 0 ? embedded->GetSubMeshes()[0].DiffuseTexture : nullptr;
			Check(externalImage && embeddedImage && embeddedImage->GetWidth() == externalImage->GetWidth()
				&& embeddedImage->GetHeight() == externalImage->GetHeight(),
				"a texture embedded in a GLB loads like the same image beside a glTF");
			Check(embedded && embedded->Reload() && embedded->GetSubMeshes()[0].DiffuseTexture == embeddedImage,
				"Model::Reload keeps an embedded texture's Texture*");
		}

		{
			std::unique_ptr<Model> full(Model::LoadFromFile("models/Fox/Fox.gltf"));
			std::unique_ptr<Model> clips(Model::LoadFromFile("models/Fox/Fox.gltf", ModelLoadParams().SetClipsOnly(true)));
			Check(full && clips && clips->GetSubMeshCount() == 0 && full->GetSubMeshCount() > 0 && clips->GetSkeleton()
				&& clips->GetSkeleton()->GetJointCount() == full->GetSkeleton()->GetJointCount()
				&& clips->GetAnimationCount() == full->GetAnimationCount(),
				"ClipsOnly loads the skeleton and clips without the meshes");
			Check(clips && clips->Reload() && clips->GetSubMeshCount() == 0 && clips->GetAnimationCount() == full->GetAnimationCount(),
				"Model::Reload keeps ClipsOnly");

			std::unique_ptr<Model> staticClips(Model::LoadFromFile("models/Duck/Duck.gltf", ModelLoadParams().SetClipsOnly(true)));
			Check(!staticClips, "ClipsOnly fails for a model without bones");
		}

		{
			constexpr const char* path = "models/NodeAnimated/NodeAnimated.gltf";
			std::unique_ptr<Model> plain(Model::LoadFromFile(path));
			Check(plain && !plain->GetSkeleton() && plain->GetAnimationCount() == 0 && plain->GetSubMeshCount() > 0,
				"a model without bones loads as a static mesh by default");

			std::unique_ptr<Model> nodes(Model::LoadFromFile(path, ModelLoadParams().SetAnimateNodes(true)));
			const Skeleton* skeleton = nodes ? nodes->GetSkeleton() : nullptr;
			const int32_t spinner = skeleton ? skeleton->FindJoint("Spinner") : Skeleton::k_InvalidJoint;
			const AnimationClip* spin = nodes ? nodes->FindAnimation("Spin") : nullptr;
			Check(spinner != Skeleton::k_InvalidJoint && nodes->GetAnimationCount() == 1 && spin
				&& std::abs(spin->GetDuration() - 1.0f) < 1e-3f && nodes->GetSubMeshCount() == 2,
				"AnimateNodes loads a model without bones with its node skeleton, clip and both meshes");

			if (spinner != Skeleton::k_InvalidJoint)
			{
				uint32_t followers = 0;
				uint32_t statics = 0;
				for (const SubMesh& subMesh : nodes->GetSubMeshes())
				{
					const std::vector<SkinnedMeshVertex>& vertices = subMesh.Mesh->GetSkinVertices();
					statics += vertices.empty() ? 1 : 0;
					const bool follows = !vertices.empty() && std::all_of(vertices.begin(), vertices.end(), [&](const SkinnedMeshVertex& v)
						{ return v.Joints.x == static_cast<uint16_t>(spinner) && v.Weights.x == 1.0f; });
					followers += follows ? 1 : 0;
				}
				Check(followers == 1 && statics == 1,
					"AnimateNodes binds the animated node's mesh rigidly to its joint and leaves the other mesh static");
			}

			if (spin && spinner != Skeleton::k_InvalidJoint)
			{
				Animator animator(skeleton);
				animator.Play(spin);
				animator.Update(0.5f);
				const glm::quat expected = glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 1.0f, 0.0f));
				Check(std::abs(glm::dot(animator.GetLocalPoses()[spinner].Rotation, expected)) > 0.9999f,
					"an animated node's clip turns its joint: 45 degrees about +Y at half the clip");
			}

			std::unique_ptr<Model> library(Model::LoadFromFile(path, ModelLoadParams().SetClipsOnly(true).SetAnimateNodes(true)));
			Check(library && library->GetSubMeshCount() == 0 && library->GetAnimationCount() == 1,
				"ClipsOnly with AnimateNodes loads the node clips without the meshes");
		}

		// Another test may still hold the Fox, with the default params it would keep.
		if (IsValidAssetHandle(assets.FindByPath("models/Fox/Fox.gltf")))
			return;

		const AssetHandle library = assets.Load("models/Fox/Fox.gltf", ModelLoadParams().SetClipsOnly(true));
		const Model* managed = assets.GetModel(library);
		Check(managed && managed->GetSubMeshCount() == 0 && managed->GetAnimationCount() > 0 && managed->GetLoadParams().ClipsOnly,
			"AssetManager::Load with ClipsOnly loads the clips without the meshes");
		Check(assets.Load("models/Fox/Fox.gltf") == library && assets.GetModel(library) == managed && managed->GetSubMeshCount() == 0,
			"a plain Load of a ClipsOnly model keeps its params");
		Check(assets.Reload(library) && assets.GetModel(library)->GetSubMeshCount() == 0, "AssetManager::Reload keeps ClipsOnly");
		assets.Remove(library);
	}

	void AssetManagerTest::Update(float deltaTime)
	{
		AssetManager& assets = Application::Get().GetAssetManager();

		if (!m_AsyncChecksDone && assets.GetPendingCount() == 0)
		{
			m_AsyncChecksDone = true;

			Check(assets.IsReady(m_AsyncTexture) && assets.GetTexture(m_AsyncTexture) != nullptr, "async texture Ready (worker thread)");
			Check(assets.IsReady(m_AsyncModel) && assets.GetModel(m_AsyncModel) != nullptr, "async model Ready (main-thread fallback)");
			Check(assets.IsReady(m_AsyncFont) && assets.GetFont(m_AsyncFont) != nullptr && assets.GetFont(m_AsyncFont)->IsValid(), "async font Ready (main-thread fallback)");
			Check(assets.IsReady(m_AsyncClip) && assets.GetAudioClip(m_AsyncClip) != nullptr, "async audio clip Ready (worker thread)");
			const Texture* asyncLut = assets.GetColourLut(m_AsyncLut);
			Check(assets.IsReady(m_AsyncLut) && asyncLut && asyncLut->GetParams().Dimension == TextureDimension::Texture3D && asyncLut->GetParams().Depth == 17,
				"async colour LUT Ready as a 17^3 Texture3D (worker thread)");

			uint32_t failed = 0;
			for (const CheckResult& check : m_Checks)
			{
				if (!check.Passed)
					failed++;
			}
			if (failed == 0)
			{
				DE_INFO("AssetManagerTest: all {} checks passed.", m_Checks.size());
				// Audible confirmation that the worker-decoded clip actually plays.
				Application::Get().GetAudioEngine().PlayOneShot(assets.GetAudioClip(m_AsyncClip), 0.5f);
			}
			else
			{
				DE_ERROR("AssetManagerTest: {} of {} checks FAILED.", failed, m_Checks.size());
			}
		}

		m_Renderer->BeginScene(m_ProjectionViewMatrix);
		m_Renderer->Clear(m_ClearColor);

		if (Texture* syncTexture = assets.GetTexture(m_SyncTexture))
			m_Renderer->DrawQuad({ -1.55f, 0.0f }, { 2.0f, 2.0f }, syncTexture);

		if (Texture* asyncTexture = assets.GetTexture(m_AsyncTexture))
			m_Renderer->DrawQuad({ 1.55f, 0.0f }, { 2.0f, 2.0f }, asyncTexture);
		else
			m_Renderer->DrawQuad({ 1.55f, 0.0f }, { 2.0f, 2.0f }, glm::vec4(0.35f, 0.35f, 0.35f, 1.0f));

		m_Renderer->EndScene();
	}

	void AssetManagerTest::Cleanup()
	{
		AssetManager& assets = Application::Get().GetAssetManager();
		assets.Remove(m_SyncTexture);
		assets.Remove(m_SyncShader);
		assets.Remove(m_FailedTexture);
		assets.Remove(m_AsyncTexture);
		assets.Remove(m_AsyncModel);
		assets.Remove(m_AsyncFont);
		assets.Remove(m_AsyncClip);
		assets.Remove(m_AsyncLut);

		Renderer2DTest::Cleanup();
	}

	void AssetManagerTest::ImGuiRender()
	{
		Renderer2DTest::ImGuiRender();

		AssetManager& assets = Application::Get().GetAssetManager();

		ImGui::Separator();
		ImGui::Text("Registered: %u  Loaded: %u  Pending: %u",
			assets.GetRegisteredCount(), assets.GetLoadedCount(), assets.GetPendingCount());

		if (ImGui::Button("Reload async texture"))
			assets.Reload(m_AsyncTexture);
		ImGui::SameLine();
		if (ImGui::Button("Unload async texture"))
			assets.Unload(m_AsyncTexture);
		ImGui::SameLine();
		if (ImGui::Button("LoadAsync again"))
		{
			assets.LoadAsync("textures/hd2.png");
		}

		ImGui::Separator();
		for (const CheckResult& check : m_Checks)
		{
			const ImVec4 color = check.Passed ? ImVec4(0.3f, 0.9f, 0.3f, 1.0f) : ImVec4(0.95f, 0.3f, 0.3f, 1.0f);
			ImGui::TextColored(color, "%s %s", check.Passed ? "[PASS]" : "[FAIL]", check.Name.c_str());
		}
		if (!m_AsyncChecksDone)
			ImGui::TextColored(ImVec4(0.9f, 0.8f, 0.3f, 1.0f), "[....] async loads in flight");
	}

}
