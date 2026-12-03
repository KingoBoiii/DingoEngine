#pragma once

#include <string>
#include <typeinfo>

#if defined(__GNUG__)
	#include <cxxabi.h>
	#include <cstdlib>
#endif

namespace Dingo::Internal
{

	// GCC's type_info::name() is the mangled name; MSVC's is already readable.
	inline std::string ReadableTypeName(const std::type_info& type)
	{
#if defined(__GNUG__)
		int status = 0;
		char* demangled = abi::__cxa_demangle(type.name(), nullptr, nullptr, &status);
		if (status == 0 && demangled)
		{
			std::string name = demangled;
			std::free(demangled);
			return name;
		}
		std::free(demangled);
#endif
		return type.name();
	}

}
