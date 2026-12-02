#include <doctest/doctest.h>

#include <DingoEngine/Scene/Entity.h>
#include <DingoEngine/Scene/Scene.h>
#include <DingoEngine/Scene/ScriptableEntity.h>

#include <memory>
#include <string>
#include <vector>

using namespace Dingo;

namespace
{
	struct Inventory;
}

namespace Dingo
{
	template<>
	struct ComponentTraits<Inventory>
	{
		static constexpr bool Copyable = false;
	};
}

namespace
{

	struct Listener { int Rate = 0; };
	struct Queue { std::vector<int> Items; };
	struct Owned { std::unique_ptr<int> Value; };
	struct Inventory { std::vector<std::unique_ptr<int>> Items; };
	struct OwnedBy { UUID Owner; };

	class Spawner : public ScriptableEntity
	{
	public:
		void OnDestroy() override
		{
			const UUID self = GetEntity().GetUUID();
			GetScene().Each<OwnedBy>([self](Entity minion, OwnedBy& owned)
			{
				if (owned.Owner == self)
					minion.Destroy();
			});
		}
	};

	std::vector<std::string> VisitNames(Scene& scene)
	{
		std::vector<std::string> names;
		scene.Each<Listener, Queue>([&](Entity entity, Listener&, Queue&) { names.push_back(entity.GetName()); });
		return names;
	}

}

TEST_CASE("Scene: game components are added, read, removed and die with their entity")
{
	Scene scene("Custom");
	Entity a = scene.CreateEntity("A");

	CHECK_FALSE(a.HasComponent<Listener>());
	Listener& listener = a.AddComponent<Listener>(Listener{ 3 });
	CHECK(listener.Rate == 3);
	CHECK(a.HasComponent<Listener>());
	CHECK(a.GetComponent<Listener>().Rate == 3);

	a.AddComponent(Listener{ 7 });
	CHECK(a.GetComponent<Listener>().Rate == 7);
	CHECK(scene.GetComponentCount<Listener>() == 1);

	a.RemoveComponent<Listener>();
	CHECK_FALSE(a.HasComponent<Listener>());
	a.RemoveComponent<Listener>();

	a.AddComponent<Queue>().Items.push_back(1);
	a.AddComponent<Owned>(Owned{ std::make_unique<int>(5) });
	CHECK(*a.GetComponent<Owned>().Value == 5);
	CHECK(a.HasComponent<TransformComponent>());

	a.Destroy();
	CHECK(scene.GetComponentCount<Queue>() == 0);
	CHECK(scene.GetComponentCount<Owned>() == 0);

	Entity b = scene.CreateEntity("B");
	CHECK_FALSE(b.HasComponent<Queue>());
	CHECK_FALSE(Entity().HasComponent<Queue>());
}

TEST_CASE("Scene: a view visits only the entities holding every type, in add order")
{
	Scene scene("View");
	for (int i = 0; i < 6; ++i)
	{
		Entity e = scene.CreateEntity("E" + std::to_string(i));
		e.AddComponent<Listener>(Listener{ i });
		if (i % 2 == 0)
			e.AddComponent<Queue>();
	}

	CHECK(VisitNames(scene) == std::vector<std::string>{ "E0", "E2", "E4" });
	CHECK(scene.View<Queue, Listener>().SizeHint() == 3);

	int sum = 0;
	scene.Each<Listener>([&](Listener& listener) { sum += listener.Rate; });
	CHECK(sum == 15);

	Entity first;
	scene.Each<Queue>([&](Entity entity, Queue&) { if (!first) first = entity; });
	first.RemoveComponent<Queue>();
	CHECK(VisitNames(scene) == std::vector<std::string>{ "E2", "E4" });
	std::vector<std::string> byQueue;
	scene.Each<Queue, Listener>([&](Entity entity, Queue&, Listener&) { byQueue.push_back(entity.GetName()); });
	CHECK(byQueue == std::vector<std::string>{ "E4", "E2" });

	scene.SortComponents<Listener>([](const Listener& a, const Listener& b) { return a.Rate > b.Rate; });
	CHECK(VisitNames(scene) == std::vector<std::string>{ "E4", "E2" });
	std::vector<int> rates;
	scene.Each<Listener>([&](Listener& listener) { rates.push_back(listener.Rate); });
	CHECK(rates == std::vector<int>{ 5, 4, 3, 2, 1, 0 });
}

TEST_CASE("Scene: the same calls give the same order in two scenes")
{
	auto build = [](Scene& scene)
	{
		std::vector<Entity> entities;
		for (int i = 0; i < 50; ++i)
		{
			Entity e = scene.CreateEntity("N" + std::to_string(i));
			e.AddComponent<Listener>(Listener{ (i * 37) % 11 });
			e.AddComponent<Queue>();
			entities.push_back(e);
		}
		for (int i = 0; i < 50; i += 7)
			entities[i].Destroy();
		for (int i = 3; i < 50; i += 9)
			entities[i].RemoveComponent<Queue>();
		scene.CreateEntity("Late").AddComponent<Listener>().Rate = 4;
		scene.SortComponents<Listener>([](const Listener& a, const Listener& b) { return a.Rate < b.Rate; });
	};

	Scene first("First");
	Scene second("Second");
	build(first);
	build(second);
	const std::vector<std::string> order = VisitNames(first);
	CHECK(order.size() == 50 - 8 - 5);
	CHECK(order == VisitNames(second));
}

TEST_CASE("Scene: changes inside Each land safely")
{
	Scene scene("Mutate");
	std::vector<Entity> entities;
	for (int i = 0; i < 5; ++i)
	{
		Entity e = scene.CreateEntity("M" + std::to_string(i));
		e.AddComponent<Listener>(Listener{ i });
		entities.push_back(e);
	}

	std::vector<int> visited;
	scene.Each<Listener>([&](Entity entity, Listener& listener)
	{
		visited.push_back(listener.Rate);
		if (listener.Rate == 0)
		{
			entities[1].RemoveComponent<Listener>();
			CHECK_FALSE(entities[1].HasComponent<Listener>());
			entities[2].Destroy();
			CHECK(entities[2].IsValid());
			scene.CreateEntity("Spawned").AddComponent<Listener>(Listener{ 99 });
			entity.RemoveComponent<Listener>();
			CHECK(listener.Rate == 0);
		}
	});

	CHECK(visited == std::vector<int>{ 0, 2, 3, 4 });
	CHECK_FALSE(entities[2].IsValid());
	CHECK(scene.GetComponentCount<Listener>() == 3);

	visited.clear();
	scene.Each<Listener>([&](Listener& listener) { visited.push_back(listener.Rate); });
	CHECK(visited == std::vector<int>{ 4, 99, 3 });
}

TEST_CASE("Scene: duplicate copies game components, Clear drops them")
{
	Scene scene("Copy");
	Entity source = scene.CreateEntity("Source");
	source.AddComponent<Listener>(Listener{ 8 });
	source.AddComponent<Owned>(Owned{ std::make_unique<int>(1) });

	Entity clone = scene.DuplicateEntity(source);
	REQUIRE(clone.HasComponent<Listener>());
	CHECK(clone.GetComponent<Listener>().Rate == 8);
	CHECK_FALSE(clone.HasComponent<Owned>());

	scene.Clear();
	CHECK(scene.GetComponentCount<Listener>() == 0);
	CHECK(VisitNames(scene).empty());
}

TEST_CASE("Scene: move-only game types, with ComponentTraits for a container of them")
{
	Scene scene("MoveOnly");
	Entity e = scene.CreateEntity("Bag");
	e.AddComponent<Inventory>().Items.push_back(std::make_unique<int>(3));
	e.AddComponent<Owned>();
	CHECK(*e.GetComponent<Inventory>().Items[0] == 3);

	Entity clone = scene.DuplicateEntity(e);
	CHECK_FALSE(clone.HasComponent<Inventory>());
	CHECK_FALSE(clone.HasComponent<Owned>());
}

TEST_CASE("Scene: a script's OnDestroy may destroy entities from an Each while a flush runs")
{
	Scene scene("Flush");
	std::vector<Entity> spawners;
	std::vector<Entity> minions;
	for (int s = 0; s < 3; ++s)
	{
		Entity spawner = scene.CreateEntity("Spawner");
		spawner.AddComponent<Listener>();
		spawner.AddScript<Spawner>();
		spawners.push_back(spawner);
		for (int m = 0; m < 40; ++m)
		{
			Entity minion = scene.CreateEntity("Minion");
			minion.AddComponent<OwnedBy>(OwnedBy{ spawner.GetUUID() });
			minions.push_back(minion);
		}
	}
	Entity bystander = scene.CreateEntity("Bystander");
	bystander.AddComponent<OwnedBy>(OwnedBy{ UUID() });

	scene.Each<Listener>([](Entity spawner, Listener&) { spawner.Destroy(); });

	for (Entity spawner : spawners)
		CHECK_FALSE(spawner.IsValid());
	bool allGone = true;
	for (Entity minion : minions)
		allGone = allGone && !minion.IsValid();
	CHECK(allGone);
	CHECK(bystander.IsValid());
	CHECK(scene.GetComponentCount<OwnedBy>() == 1);
}

namespace
{

	std::vector<std::string>* g_UpdateOrder = nullptr;

	class OrderScript : public ScriptableEntity
	{
	public:
		void OnUpdate(float) override { g_UpdateOrder->push_back(GetEntity().GetName()); }
	};

	class SpawnOnUpdate : public ScriptableEntity
	{
	public:
		void OnUpdate(float) override
		{
			g_UpdateOrder->push_back(GetEntity().GetName());
			if (!m_Spawned)
			{
				m_Spawned = true;
				GetScene().CreateEntity("Late").AddScript<OrderScript>();
			}
		}

	private:
		bool m_Spawned = false;
	};

	class SelfDestroyOnUpdate : public ScriptableEntity
	{
	public:
		void OnUpdate(float) override
		{
			g_UpdateOrder->push_back(GetEntity().GetName());
			GetEntity().Destroy();
		}
	};

	class KillOnUpdate : public ScriptableEntity
	{
	public:
		explicit KillOnUpdate(Entity target) : m_Target(target) {}

		void OnUpdate(float) override
		{
			g_UpdateOrder->push_back(GetEntity().GetName());
			if (m_Target.IsValid())
				m_Target.Destroy();
		}

	private:
		Entity m_Target;
	};

	class DestroyThenCreate : public ScriptableEntity
	{
	public:
		explicit DestroyThenCreate(Entity victim) : m_Victim(victim) {}

		void OnUpdate(float) override
		{
			g_UpdateOrder->push_back(GetEntity().GetName());
			if (m_Frame == 0 && m_Victim.IsValid())
				m_Victim.Destroy();
			else if (m_Frame == 1)
				GetScene().CreateEntity("N").AddScript<OrderScript>();
			++m_Frame;
		}

	private:
		Entity m_Victim;
		int m_Frame = 0;
	};

	class CountScripts : public ScriptableEntity
	{
	public:
		void OnUpdate(float) override
		{
			g_UpdateOrder->push_back(GetEntity().GetName());
			g_Counted = GetScene().CountScriptsOfType<OrderScript>();
		}

		static inline size_t g_Counted = 0;
	};

	class ReattachOnDestroy : public ScriptableEntity
	{
	public:
		void OnDestroy() override { GetEntity().AddScript<OrderScript>(); }
	};

	class StartSpawner : public OrderScript
	{
	public:
		void OnStart() override { GetScene().CreateEntity("Child").AddScript<OrderScript>(); }
	};

	int g_Destroyed = 0;

	class KillNeighbourOnDestroy : public ScriptableEntity
	{
	public:
		explicit KillNeighbourOnDestroy(Entity neighbour) : m_Neighbour(neighbour) {}

		void OnDestroy() override
		{
			++g_Destroyed;
			if (m_Neighbour.IsValid())
				m_Neighbour.Destroy();
		}

	private:
		Entity m_Neighbour;
	};

	std::vector<std::string> RunOneUpdate(Scene& scene)
	{
		std::vector<std::string> order;
		g_UpdateOrder = &order;
		scene.OnUpdate(1.0f / 60.0f);
		g_UpdateOrder = nullptr;
		return order;
	}

}

TEST_CASE("Scene: scripts update in entity index order, not hash order")
{
	using Names = std::vector<std::string>;

	Scene scene("ScriptOrder");
	Entity a = scene.CreateEntity("A");
	Entity b = scene.CreateEntity("B");
	Entity c = scene.CreateEntity("C");
	a.AddScript<OrderScript>();
	b.AddScript<OrderScript>();
	c.AddScript<OrderScript>();
	scene.OnStart();

	CHECK(RunOneUpdate(scene) == Names{ "A", "B", "C" });

	SUBCASE("a destroyed script drops out and its entity index is reused in place")
	{
		b.Destroy();
		Entity d = scene.CreateEntity("D");
		d.AddScript<OrderScript>();
		CHECK(RunOneUpdate(scene) == Names{ "A", "D", "C" });
		CHECK(RunOneUpdate(scene) == Names{ "A", "D", "C" });
	}

	SUBCASE("a script added after the last index runs last")
	{
		c.Destroy();
		Entity d = scene.CreateEntity("D");
		d.AddScript<OrderScript>();
		Entity e = scene.CreateEntity("E");
		e.AddScript<OrderScript>();
		CHECK(RunOneUpdate(scene) == Names{ "A", "B", "D", "E" });
	}

	SUBCASE("removing a script keeps the rest in order")
	{
		b.RemoveScript();
		CHECK(RunOneUpdate(scene) == Names{ "A", "C" });
	}

	SUBCASE("a script spawned during an update runs from the next frame")
	{
		Entity spawner = scene.CreateEntity("S");
		spawner.AddScript<SpawnOnUpdate>();
		CHECK(RunOneUpdate(scene) == Names{ "A", "B", "C", "S" });
		CHECK(RunOneUpdate(scene) == Names{ "A", "B", "C", "S", "Late" });
	}

	SUBCASE("a script destroying its own entity runs once and drops out")
	{
		Entity s = scene.CreateEntity("S");
		s.AddScript<SelfDestroyOnUpdate>();
		CHECK(RunOneUpdate(scene) == Names{ "A", "B", "C", "S" });
		CHECK(RunOneUpdate(scene) == Names{ "A", "B", "C" });
	}

	SUBCASE("a script destroying another entity lets the rest of the pass finish")
	{
		a.RemoveScript();
		a.AddScript<KillOnUpdate>(c);
		CHECK(RunOneUpdate(scene) == Names{ "A", "B", "C" });
		CHECK(RunOneUpdate(scene) == Names{ "A", "B" });
	}

	SUBCASE("an entity created into a recycled index mid-update takes its slot next frame")
	{
		Entity s = scene.CreateEntity("S");
		s.AddScript<DestroyThenCreate>(b);
		CHECK(RunOneUpdate(scene) == Names{ "A", "B", "C", "S" });
		CHECK(RunOneUpdate(scene) == Names{ "A", "C", "S" });
		CHECK(RunOneUpdate(scene) == Names{ "A", "N", "C", "S" });
	}

	SUBCASE("ForEach nested in OnUpdate visits every script")
	{
		a.RemoveScript();
		a.AddScript<CountScripts>();
		CountScripts::g_Counted = 0;
		CHECK(RunOneUpdate(scene) == Names{ "A", "B", "C" });
		CHECK(CountScripts::g_Counted == 2);
	}

	SUBCASE("a script attached in OnDestroy of the one it replaces ends up alone")
	{
		a.RemoveScript();
		a.AddScript<ReattachOnDestroy>();
		a.AddScript<OrderScript>();
		CHECK(RunOneUpdate(scene) == Names{ "A", "B", "C" });
		CHECK(scene.CountScriptsOfType<OrderScript>() == 3);
	}

	SUBCASE("the order survives stopping and restarting the scene")
	{
		scene.OnStop();
		scene.OnStart();
		CHECK(RunOneUpdate(scene) == Names{ "A", "B", "C" });
	}
}

TEST_CASE("Scene: a script attached from OnStart runs from the next update")
{
	Scene scene("StartAttach");
	scene.CreateEntity("P").AddScript<StartSpawner>();
	scene.OnStart();
	CHECK(RunOneUpdate(scene) == std::vector<std::string>{ "P", "Child" });
	CHECK(RunOneUpdate(scene) == std::vector<std::string>{ "P", "Child" });
}

TEST_CASE("Scene: Clear detaches every script once while OnDestroy destroys neighbours")
{
	Scene scene("ClearKill");
	Entity a = scene.CreateEntity("A");
	Entity b = scene.CreateEntity("B");
	Entity c = scene.CreateEntity("C");
	a.AddScript<KillNeighbourOnDestroy>(b);
	b.AddScript<KillNeighbourOnDestroy>(c);
	c.AddScript<KillNeighbourOnDestroy>(a);
	scene.OnStart();

	g_Destroyed = 0;
	scene.Clear();
	CHECK(g_Destroyed == 3);
	CHECK_FALSE(a.IsValid());
	CHECK(RunOneUpdate(scene).empty());
}
