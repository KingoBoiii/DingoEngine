#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "DingoEngine/Core/LogLifecycle.h"

int main(int argc, char** argv)
{
	Dingo::Internal::InitializeLog();

	doctest::Context context(argc, argv);
	const int result = context.run();

	Dingo::Internal::ShutdownLog();
	return result;
}
