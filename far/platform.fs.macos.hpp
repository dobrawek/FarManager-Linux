// Narrow C++ bridge to Foundation. No Objective-C compiler or additional link flags.
#pragma once

#include <cerrno>
#include <cstring>
#include <dlfcn.h>
#include <string>

namespace os::fs::macos
{
	// Opaque runtime handles avoid colliding with Far's Win32 BOOL typedef.
	using id = void*;
	using Class = void*;
	using SEL = void*;
#if defined(__arm64__)
	using objc_bool = bool;
#else
	using objc_bool = signed char;
#endif
	class foundation
	{
		// Keep Foundation loaded for the lifetime of its Objective-C classes.
		void* Module = dlopen("/System/Library/Frameworks/Foundation.framework/Foundation", RTLD_LAZY | RTLD_LOCAL);
		using class_fn = Class (*)(const char*);
		using selector_fn = SEL (*)(const char*);
		class_fn ClassNamed = Module? reinterpret_cast<class_fn>(dlsym(Module, "objc_getClass")) : nullptr;
		selector_fn Selector = Module? reinterpret_cast<selector_fn>(dlsym(Module, "sel_registerName")) : nullptr;
		void* Send = Module? dlsym(Module, "objc_msgSend") : nullptr;

	public:
		explicit operator bool() const { return ClassNamed && Selector && Send; }
		id type(const char* Name) const { return reinterpret_cast<id>(ClassNamed(Name)); }

		// Each call uses the exact non-variadic ABI, including Apple's BOOL (bool on arm64).
		template<typename Result = id, typename... Args>
		Result call(id Object, const char* Name, Args... Arguments) const
		{
			return reinterpret_cast<Result (*)(id, SEL, Args...)>(Send)(Object, Selector(Name), Arguments...);
		}

		int error(id Error) const
		{
			for (unsigned Depth = 0; Error && Depth != 8; ++Depth)
			{
				const auto Domain = call<const char*>(call(Error, "domain"), "UTF8String");
				const auto Code = call<long>(Error, "code");
				if (Domain && !std::strcmp(Domain, "NSPOSIXErrorDomain") && Code > 0 && Code < 4096)
					return static_cast<int>(Code);
				if (Domain && !std::strcmp(Domain, "NSCocoaErrorDomain"))
				{
					switch (Code)
					{
					case 4: case 260: return ENOENT;
					case 257: case 513: return EACCES;
					case 516: return EEXIST;
					case 640: return ENOSPC;
					case 642: return EROFS;
					case 3072: return ECANCELED;
					case 3328: return ENOTSUP;
					}
				}
				const auto Key = call(type("NSString"), "stringWithUTF8String:", "NSUnderlyingError");
				Error = call(call(Error, "userInfo"), "objectForKey:", Key);
			}
			return EIO;
		}
	};

	// Path is absolute, with only its parent resolved; the final symlink is never resolved.
	// ResultingPath is for tests / callers needing the system-selected collision-safe name.
	inline bool trash(std::string const& Path, std::string* ResultingPath = nullptr)
	{
		if (Path.empty() || Path.front() != '/' || Path.find('\0') != Path.npos)
		{
			errno = EINVAL;
			return false;
		}
		static const foundation Api;
		if (!Api) { errno = ENOTSUP; return false; }
		const auto Pool = Api.call(Api.type("NSAutoreleasePool"), "new");
		if (!Pool) { errno = ENOMEM; return false; }
		const auto Url = Api.call(Api.type("NSURL"), "fileURLWithFileSystemRepresentation:isDirectory:relativeToURL:", Path.c_str(), static_cast<objc_bool>(false), static_cast<id>(nullptr));
		const auto Manager = Api.call(Api.type("NSFileManager"), "new");
		id Error = nullptr, Result = nullptr;
		const auto Success = Url && Manager && Api.call<objc_bool>(Manager, "trashItemAtURL:resultingItemURL:error:", Url, &Result, &Error);
		const auto ErrorCode = Success? 0 : Api.error(Error);
		if (Success && ResultingPath)
		{
			const auto Native = Api.call<const char*>(Result, "fileSystemRepresentation");
			if (Native) *ResultingPath = Native;
		}
		Api.call<void>(Manager, "release");
		Api.call<void>(Pool, "drain");
		if (!Success) errno = ErrorCode;
		return Success;
	}
}
