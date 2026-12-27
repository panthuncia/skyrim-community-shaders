// What an unhandled C++ exception says, read from its exception record as the crash handler's filter does.

#undef NDEBUG
#include "Utils/CppException.h"

#include <cassert>
#include <stdexcept>
#include <string>

namespace
{
	Util::CppException::Text text;
	bool described = false;

	LONG Read(const EXCEPTION_POINTERS* a_exception)
	{
		text = {};
		described = Util::CppException::Describe(*a_exception->ExceptionRecord, text);
		return EXCEPTION_EXECUTE_HANDLER;
	}

	void Run(void (*a_throw)())
	{
		__try {
			a_throw();
		} __except (Read(GetExceptionInformation())) {
		}
	}

	struct Other
	{
		std::string words = "second base";
		virtual ~Other() = default;
	};
	struct Second :
	    Other,
	    std::runtime_error
	{
		Second() :
			std::runtime_error("second base's message") {}
	};
	struct Virtual :
	    virtual std::exception
	{
		const char* what() const noexcept override { return "a virtual base's message"; }
	};
}

int main()
{
	Run([] { throw std::runtime_error("Out of descriptor heap space"); });
	assert(described && std::string(text.what) == "Out of descriptor heap space" && std::string(text.type).find("runtime_error") != std::string::npos);
	Run([] { throw Second(); });
	assert(described && std::string(text.what) == "second base's message" && std::string(text.type).find("Second") != std::string::npos);
	Run([] { throw Virtual(); });
	assert(described && std::string(text.what) == "a virtual base's message");
	Run([] { throw std::runtime_error(std::string(5000, 'x')); });
	assert(described && std::string(text.what) == std::string(sizeof(text.what) - 1, 'x'));
	Run([] { throw 5; });
	assert(described && !*text.what && std::string(text.type) == ".H");
	Run([] { *static_cast<volatile int*>(nullptr) = 0; });
	assert(!described);
	return 0;
}
