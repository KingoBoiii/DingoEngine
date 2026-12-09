#pragma once
#include "Farm/GameState.h"

namespace Dingo
{

	// The trades, gifts and chats that change the farm's shared state. In single player they act on GameState
	// directly; a co-op client sends them to the host, which runs them on that guest's pack.
	class FarmActions
	{
	public:
		virtual ~FarmActions() = default;

		virtual TradeResult BuyItem(ItemId item, int count) = 0;
		virtual TradeResult BuyPlan(BuildId build) = 0;
		virtual TradeResult SellItem(ItemId item, int count) = 0;
		virtual TradeResult Ship(ItemId item, int count) = 0;
		virtual TradeResult Retrieve(ItemId item, int count) = 0;
		// One `item` to the board's request from `villager`, without the friendship gift.
		virtual TradeResult BoardGive(VillagerId villager, ItemId item) = 0;
		// Hands `item` over only when the villager would take it as Loved or Fine.
		virtual GiftOutcome Gift(VillagerId villager, ItemId item) = 0;
		virtual int Talk(VillagerId villager) = 0;
		virtual bool AcknowledgeFestival() = 0;
	};

	class LocalFarmActions final : public FarmActions
	{
	public:
		LocalFarmActions(const ValleyDirector& director, GameState& state);

		TradeResult BuyItem(ItemId item, int count) override;
		TradeResult BuyPlan(BuildId build) override;
		TradeResult SellItem(ItemId item, int count) override;
		TradeResult Ship(ItemId item, int count) override;
		TradeResult Retrieve(ItemId item, int count) override;
		TradeResult BoardGive(VillagerId villager, ItemId item) override;
		GiftOutcome Gift(VillagerId villager, ItemId item) override;
		int Talk(VillagerId villager) override;
		bool AcknowledgeFestival() override;

	private:
		int Day() const { return m_Director.GetCalendar().GetAbsoluteDay(); }

	private:
		const ValleyDirector& m_Director;
		GameState& m_State;
	};

}
