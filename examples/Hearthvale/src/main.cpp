#include <DingoEngine/EntryPoint.h>
#include <DingoPackKey.h>
#include <DingoEngine/Core/Platform.h>
#include <DingoEngine/Networking/NetLayer.h>

#include "HearthvaleLayer.h"
#include "LaunchOptions.h"
#include "Net/CoopMessages.h"

#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

namespace Dingo
{

	// Guest packs are saved by name, so two players called "Farmer" would share one.
	static std::string DefaultPlayerName()
	{
#if defined(_WIN32)
		const wchar_t* user = _wgetenv(L"USERNAME");
#else
		const char* user = std::getenv("USER");
#endif
		std::string name;
		for (; user && *user && name.size() < 16; ++user)
		{
			const auto c = *user;
			if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '_')
				name.push_back(static_cast<char>(c));
		}
		return name.empty() ? std::string("Farmer") : name;
	}

	class HearthvaleApplication : public Application
	{
	public:
		HearthvaleApplication(const Dingo::ApplicationParams& params)
			: Application(params)
		{}
		virtual ~HearthvaleApplication() = default;

	protected:
		virtual void OnInitialize() override
		{
			const LaunchOptions& options = GetLaunchOptions();
			Networking::NetLayer* net = nullptr;
			if (!IsScripted(options) || options.Host || !options.Join.empty() || options.Lan)
			{
				Networking::NetParams params;
				params.MaxPlayers = options.Players;
				params.PlayerName = options.Name.empty() ? DefaultPlayerName() : options.Name;
				params.Protocol = COOP_PROTOCOL;
				params.LagMs = options.NetLagMs;
				params.JitterMs = options.NetJitterMs;
				params.LossPercent = options.NetLossPercent;
				net = new Networking::NetLayer(std::move(params));
				PushLayer(net);
			}
			m_Game = new HearthvaleLayer(net);
			PushLayer(m_Game);
		}

		virtual void OnDestroy() override
		{
			if (m_Game)
				m_Game->ShutdownCoop();
		}

	private:
		HearthvaleLayer* m_Game = nullptr;
	};

}

static bool ParseVSync(const Dingo::ApplicationCommandLineArgs& args, bool defaultValue)
{
	if (const std::optional<std::string_view> value = args.Get("vsync"))
	{
		if (*value == "off" || *value == "0" || *value == "false")
			return false;
		if (*value == "on" || *value == "1" || *value == "true")
			return true;
		if (!value->empty())
			DE_WARN("Hearthvale: ignoring --vsync={} (expected on/1/true or off/0/false)", *value);
	}
	return defaultValue;
}

Dingo::Application* Dingo::CreateApplication(Dingo::ApplicationCommandLineArgs args)
{
	const LaunchOptions& options = ParseLaunchOptions(args);
	// Nobody watches a scripted run, and an unfocused window would pause it.
	const bool background = IsScripted(options);

	ApplicationParams params = ApplicationParams{
		.CommandLineArgs = args,
		.Window = {
			.Title = "[Example] Hearthvale (Farming and Building) - Dingo Engine",
			.Width = 1600,
			.Height = 900,
			.VSync = ParseVSync(args, !(options.Autoplay || options.Perf)),
			.Resizable = false,
		},
		.Assets = AssetManagerParams()
			.SetPackageKey(Dingo::Generated::GetPackageKey())
			.SetRootDirectory(Platform::FindDirectoryUpward("assets").value_or("assets")),
		.EnableImGui = false,
		.UpdateInBackground = background,
	};

	return new HearthvaleApplication(params);
}
