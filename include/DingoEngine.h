#pragma once

#include "DingoEngine/Log.h"
#include "DingoEngine/Version.h"

#include "DingoEngine/Runtime/Application.h"
#include "DingoEngine/Core/Layer.h"
#include "DingoEngine/Core/Input.h"
#include "DingoEngine/Core/CursorMode.h"
#include "DingoEngine/Core/FatalError.h"
#include "DingoEngine/Core/FileSystem.h"
#include "DingoEngine/Core/VirtualFileSystem.h"
#include "DingoEngine/Core/KeyCodes.h"
#include "DingoEngine/Core/PerspectiveCamera.h"
#include "DingoEngine/Core/Profiler.h"
#include "DingoEngine/Core/Ray.h"
#include "DingoEngine/Core/SaveData.h"
#include "DingoEngine/Runtime/Settings.h"
#include "DingoEngine/Core/UUID.h"

#include "DingoEngine/Windowing/DisplayMode.h"
#include "DingoEngine/Windowing/Window.h"

// ----------------------------------------------------------------------
// Scene / ECS
// ----------------------------------------------------------------------

#include "DingoEngine/Scene/Components.h"
#include "DingoEngine/Scene/Entity.h"
#include "DingoEngine/Scene/GlobalIllumination.h"
#include "DingoEngine/Scene/ScriptableEntity.h"
#include "DingoEngine/Scene/Scene.h"
#include "DingoEngine/Scene/SceneManager.h"
#include "DingoEngine/Scene/SceneRenderer.h"
#include "DingoEngine/Scene/SceneResources.h"
#include "DingoEngine/Scene/SceneSerializer.h"

// ----------------------------------------------------------------------
// Physics (3D)
// ----------------------------------------------------------------------

#include "DingoEngine/Physics/3D/PhysicsTypes3D.h"
#include "DingoEngine/Physics/3D/CharacterController3D.h"
#include "DingoEngine/Physics/3D/Physics3D.h"

// ----------------------------------------------------------------------
// Events
// ----------------------------------------------------------------------

#include "DingoEngine/Events/Event.h"
#include "DingoEngine/Events/EventQueue.h"
#include "DingoEngine/Events/WindowEvents.h"
#include "DingoEngine/Events/KeyEvents.h"
#include "DingoEngine/Events/MouseEvents.h"
#include "DingoEngine/Events/GamepadEvents.h"

// ----------------------------------------------------------------------
// Graphics
// ----------------------------------------------------------------------

#include "DingoEngine/Graphics/GraphicsContext.h"
#include "DingoEngine/Graphics/Renderer.h"
#include "DingoEngine/Graphics/HdrOutput.h"
#include "DingoEngine/Graphics/Renderer2D.h"
#include "DingoEngine/Graphics/Renderer3D.h"
#include "DingoEngine/Graphics/PostProcess.h"
#include "DingoEngine/Graphics/Particles.h"
#include "DingoEngine/Graphics/Shader.h"
#include "DingoEngine/Graphics/Framebuffer.h"
#include "DingoEngine/Graphics/Frustum.h"
#include "DingoEngine/Graphics/Pipeline.h"
#include "DingoEngine/Graphics/Viewport.h"
#include "DingoEngine/Graphics/ComputePass.h"
#include "DingoEngine/Graphics/GraphicsBuffer.h"
#include "DingoEngine/Graphics/Texture.h"
#include "DingoEngine/Graphics/Font.h"
#include "DingoEngine/Graphics/Mesh.h"
#include "DingoEngine/Graphics/Material.h"
#include "DingoEngine/Graphics/PbrMaterial.h"
#include "DingoEngine/Graphics/Environment.h"
#include "DingoEngine/Graphics/IrradianceVolume.h"
#include "DingoEngine/Graphics/StaticBatch.h"
#include "DingoEngine/Graphics/SurfaceOverride.h"
#include "DingoEngine/Graphics/Model.h"
#include "DingoEngine/Graphics/Animator.h"

// ----------------------------------------------------------------------
// UI
// ----------------------------------------------------------------------

#include "DingoEngine/UI/UI.h"
#include "DingoEngine/UI/DingoUI.h"

// ----------------------------------------------------------------------
// Audio
// ----------------------------------------------------------------------

#include "DingoEngine/Audio/AudioTypes.h"
#include "DingoEngine/Audio/AudioEngine.h"

// ----------------------------------------------------------------------
// Assets
// ----------------------------------------------------------------------

#include "DingoEngine/Asset/AssetTypes.h"
#include "DingoEngine/Asset/AssetMetadata.h"
#include "DingoEngine/Asset/AssetManager.h"
#include "DingoEngine/Asset/Prefab.h"

