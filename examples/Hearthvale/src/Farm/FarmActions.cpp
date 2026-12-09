#include "Farm/FarmActions.h"

namespace Dingo
{

	LocalFarmActions::LocalFarmActions(const ValleyDirector& director, GameState& state)
		: m_Director(director), m_State(state)
	{
	}

	TradeResult LocalFarmActions::BuyItem(ItemId item, int count)
	{
		return ShopBuyItem(m_State.Pack, item, count);
	}

	TradeResult LocalFarmActions::BuyPlan(BuildId build)
	{
		return ShopBuyPlan(m_State.Pack, build);
	}

	TradeResult LocalFarmActions::SellItem(ItemId item, int count)
	{
		return ShopSellItem(m_State.Pack, item, count);
	}

	TradeResult LocalFarmActions::Ship(ItemId item, int count)
	{
		return m_State.Bin.Ship(m_State.Pack, item, count);
	}

	TradeResult LocalFarmActions::Retrieve(ItemId item, int count)
	{
		return m_State.Bin.Retrieve(m_State.Pack, item, count);
	}

	TradeResult LocalFarmActions::BoardGive(VillagerId villager, ItemId item)
	{
		return GiveGift(m_State.Pack, m_State.Board, villager, item, Day());
	}

	GiftOutcome LocalFarmActions::Gift(VillagerId villager, ItemId item)
	{
		const int day = Day();
		const GiftOutcome outcome = m_State.Bonds.Evaluate(villager, item, day);
		if (outcome == GiftOutcome::Loved || outcome == GiftOutcome::Fine)
		{
			GiveGift(m_State.Pack, m_State.Board, villager, item, day);
			m_State.Bonds.Give(villager, item, day);
		}
		return outcome;
	}

	int LocalFarmActions::Talk(VillagerId villager)
	{
		return m_State.Bonds.Talk(villager, Day());
	}

	bool LocalFarmActions::AcknowledgeFestival()
	{
		return m_State.Board.AcknowledgeFestival(m_Director.GetGrid());
	}

}
