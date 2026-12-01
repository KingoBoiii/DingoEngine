#include <doctest/doctest.h>

#include "DingoEngine/Core/AssetPath.h"
#include "DingoEngine/Core/FileWatch.h"

#include <chrono>

using namespace Dingo;

namespace
{
	std::filesystem::file_time_type StampAt(int seconds)
	{
		return std::filesystem::file_time_type{} + std::chrono::seconds(seconds);
	}
}

TEST_CASE("FileWatch: a change fires OnChanged once it repeats, never while the stamp keeps moving")
{
	std::filesystem::file_time_type stamp = StampAt(10);
	int fired = 0;

	Internal::FileWatch watch;
	watch.Owner = &stamp;
	watch.Path = "watched.glsl";
	watch.ReadStamp = [&stamp] { return stamp; };
	watch.OnChanged = [&fired] { ++fired; };
	Internal::AddFileWatch(std::move(watch));

	Internal::PollFileWatches();
	CHECK(fired == 0);

	stamp = StampAt(20);
	Internal::PollFileWatches();
	CHECK(fired == 0);
	stamp = StampAt(21);
	Internal::PollFileWatches();
	CHECK(fired == 0);
	Internal::PollFileWatches();
	CHECK(fired == 1);
	Internal::PollFileWatches();
	CHECK(fired == 1);

	Internal::RemoveFileWatch(&stamp);
}

TEST_CASE("FileWatch: a missing file never fires, and a restamp swallows edits made while polling was off")
{
	std::filesystem::file_time_type stamp = StampAt(10);
	int fired = 0;

	Internal::FileWatch watch;
	watch.Owner = &stamp;
	watch.ReadStamp = [&stamp] { return stamp; };
	watch.OnChanged = [&fired] { ++fired; };
	Internal::AddFileWatch(std::move(watch));

	stamp = std::filesystem::file_time_type{};
	Internal::PollFileWatches();
	Internal::PollFileWatches();
	CHECK(fired == 0);

	stamp = StampAt(30);
	Internal::RestampFileWatches();
	Internal::PollFileWatches();
	Internal::PollFileWatches();
	CHECK(fired == 0);

	Internal::RemoveFileWatch(&stamp);
}

TEST_CASE("FileWatch: one watch per owner, and a removed watch stays silent")
{
	std::filesystem::file_time_type stamp = StampAt(10);
	int first = 0;
	int second = 0;

	Internal::FileWatch a;
	a.Owner = &stamp;
	a.ReadStamp = [&stamp] { return stamp; };
	a.OnChanged = [&first] { ++first; };
	Internal::AddFileWatch(std::move(a));

	Internal::FileWatch b;
	b.Owner = &stamp;
	b.ReadStamp = [&stamp] { return stamp; };
	b.OnChanged = [&second] { ++second; };
	Internal::AddFileWatch(std::move(b));

	stamp = StampAt(40);
	Internal::PollFileWatches();
	Internal::PollFileWatches();
	CHECK(first == 1);
	CHECK(second == 0);

	Internal::RemoveFileWatch(&stamp);
	stamp = StampAt(50);
	Internal::PollFileWatches();
	Internal::PollFileWatches();
	CHECK(first == 1);
}

TEST_CASE("ResolveRawAssetPath: empty and absolute paths come back unchanged")
{
	CHECK(Internal::ResolveRawAssetPath({}).empty());

	const std::filesystem::path absolute = std::filesystem::absolute("somewhere/file.png");
	CHECK(Internal::ResolveRawAssetPath(absolute) == absolute);
}
