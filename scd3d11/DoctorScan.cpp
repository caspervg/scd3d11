/*
 *  SCD3D11 - a free Direct3D 11 driver for SimCity 4's SimGL interface
 *  Copyright (C) 2026
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation, under
 *  version 2.1 of the License, or (at your option) any later version.
 */

#include "Doctor.h"

#include "Diagnostics.h"
#include "GameVersion.h"
#include "LiveShadowHooks.h"
#include "OptionsApi.h"
#include "Settings.h"
#include "ShadowRegistry.h"

#include "FileSystem.h"
#include "IniReader.h"

#include <GZCLSIDDefs.h>
#include <GZServPtrs.h>
#include <SC4NotificationDialog.h>
#include "cIGZGDriver.h"
#include <cGZDisplayMetrics.h>
#include <cIGZCmdLine.h>
#include <cIGZFrameWork.h>
#include <cIGZGraphicSystem.h>
#include <cIGZGraphicSystem2.h>
#include <cIGZMessage2.h>
#include <cIGZMessageServer2.h>
#include <cIGZMessageTarget2.h>
#include <cISC4App.h>
#include <SC4Preferences.h>
#include <cRZBaseString.h>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <thread>

#include <windows.h>
#include <dxgi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <wininet.h>
#include <wrl/client.h>

namespace nSCD3D11::Doctor {
	namespace {
		// Set when CheckRequestedScreenMode replaced a full-screen size the screen lacks, for the report.
		std::string gScreenModeWarning;
		// Why Direct3D 11 did not start, and whether LeaveSoftwareMode found the marker of a failed start.
		std::string gStartFailure;
		bool gSoftwareRetryFailed = false;
		// Written when SCD3D11 takes SC4 out of software mode or cannot start, and deleted when a start
		// succeeds. Holds the reason of the failure, if known.
		constexpr wchar_t kSoftwareMarker[] = L"SCD3D11-software.txt";
		// The LUID of the GPU SCD3D11 draws on and its window, once it has a device.
		std::optional<uint64_t> gActiveAdapter;
		HWND gGameWindow = nullptr;

		std::string Utf8(std::wstring_view text) {
			if (text.empty()) return {};
			int const size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0,
			                                     nullptr, nullptr);
			std::string result(static_cast<size_t>(size), '\0');
			WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size, nullptr,
			                    nullptr);
			return result;
		}

		std::wstring ModulePath(HMODULE module) {
			wchar_t path[MAX_PATH]{};
			DWORD const length = GetModuleFileNameW(module, path, MAX_PATH);
			return length == 0 || length == MAX_PATH ? std::wstring() : std::wstring(path, length);
		}

		HMODULE ModuleAt(void const *address) {
			HMODULE module = nullptr;
			GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			                   static_cast<LPCWSTR>(address), &module);
			return module;
		}

		// The product name and version from a file's version resource.
		Module Describe(std::wstring const &path) {
			Module module{Utf8(path), {}, {}};
			DWORD handle = 0;
			DWORD const size = GetFileVersionInfoSizeW(path.c_str(), &handle);
			if (size == 0) return module;
			std::vector<uint8_t> data(size);
			if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return module;

			VS_FIXEDFILEINFO *fixed = nullptr;
			UINT length = 0;
			if (VerQueryValueW(data.data(), L"\\", reinterpret_cast<void **>(&fixed), &length) && fixed != nullptr) {
				char version[32];
				sprintf_s(version, "%u.%u.%u.%u", HIWORD(fixed->dwProductVersionMS), LOWORD(fixed->dwProductVersionMS),
				          HIWORD(fixed->dwProductVersionLS), LOWORD(fixed->dwProductVersionLS));
				module.version = version;
			}
			struct Translation {
				WORD language;
				WORD codePage;
			} *translation = nullptr;
			if (VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void **>(&translation),
			                   &length) && length >= sizeof(Translation)) {
				wchar_t key[64];
				swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\ProductName", translation->language, translation->codePage);
				wchar_t *product = nullptr;
				if (VerQueryValueW(data.data(), key, reinterpret_cast<void **>(&product), &length) && product != nullptr) {
					module.product = Utf8(product);
				}
			}
			return module;
		}

		// The DLLs a DLL imports, in lower case. Maps it as an image without loading what it imports or
		// running it, then reads its import table.
		std::vector<std::string> Imports(std::filesystem::path const &file) {
			std::vector<std::string> names;
			HMODULE const image = LoadLibraryExW(file.c_str(), nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
			if (image == nullptr) return names;
			// The low bits of the handle mark it as a resource mapping.
			auto const base = reinterpret_cast<uint8_t const *>(reinterpret_cast<uintptr_t>(image) & ~uintptr_t(3));
			auto const headers = reinterpret_cast<IMAGE_NT_HEADERS32 const *>(
				base + reinterpret_cast<IMAGE_DOS_HEADER const *>(base)->e_lfanew);
			if (headers->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
				IMAGE_DATA_DIRECTORY const &imports = headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
				for (auto entry = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR const *>(base + imports.VirtualAddress);
				     imports.VirtualAddress != 0 && entry->Name != 0; ++entry) {
					std::string name = reinterpret_cast<char const *>(base + entry->Name);
					for (char &character : name) character = static_cast<char>(tolower(static_cast<unsigned char>(character)));
					names.push_back(std::move(name));
				}
			}
			FreeLibrary(image);
			return names;
		}

		// SC4 loads the DLLs at the top of the game's Plugins folder and of the user's.
		std::vector<std::filesystem::path> PluginDlls(std::filesystem::path const &userFolder) {
			std::set<std::filesystem::path> folders{
				std::filesystem::path(ModulePath(nullptr)).parent_path().parent_path() / L"Plugins", userFolder / L"Plugins",
				std::filesystem::path(ModulePath(ModuleAt(reinterpret_cast<void *>(&Run)))).parent_path()};
			std::vector<std::filesystem::path> plugins;
			for (std::filesystem::path const &folder : folders) {
				std::error_code error;
				for (auto const &entry : std::filesystem::directory_iterator(folder, error)) {
					if (_wcsicmp(entry.path().extension().c_str(), L".dll") == 0) plugins.push_back(entry.path());
				}
			}
			return plugins;
		}

		// The Visual C++ runtime DLLs plugins built with /MD import. Windows 10 ships the universal C runtime
		// they also need, so only these come from the Redistributable.
		bool IsVisualCppRuntime(std::string const &name) {
			return name.starts_with("msvcp140") || name.starts_with("vcruntime140") || name == "concrt140.dll";
		}

		// The debug runtime a debug build imports instead: msvcp140d.dll, vcruntime140d.dll, vcruntime140_1d.dll,
		// msvcp140d_atomic_wait.dll, concrt140d.dll and ucrtbased.dll. No Redistributable has them, only Visual
		// Studio does.
		bool IsDebugVisualCppRuntime(std::string const &name) {
			if (name == "ucrtbased.dll") return true;
			if (!IsVisualCppRuntime(name) && name != "concrt140d.dll") return false;
			std::string_view const stem = std::string_view(name).substr(0, name.size() - 4);
			return name.ends_with(".dll") && (stem.ends_with('d') || stem.find("140d") != std::string_view::npos);
		}

		// Whether the loader finds a DLL by name, searching where it would for a plugin's imports.
		bool CanLoad(std::string const &name) {
			std::wstring const wide(name.begin(), name.end());
			if (GetModuleHandleW(wide.c_str()) != nullptr) return true;
			HMODULE const module = LoadLibraryExW(wide.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
			if (module == nullptr) return false;
			FreeLibrary(module);
			return true;
		}

		void ReadPlugins(Environment &environment, std::filesystem::path const &userFolder) {
			std::set<std::string> missing;
			std::set<std::string> missingDebug;
			for (std::filesystem::path const &plugin : PluginDlls(userFolder)) {
				std::string const name = Utf8(plugin.filename().wstring());
				bool needsMissingRuntime = false;
				bool needsMissingDebugRuntime = false;
				for (std::string const &import : Imports(plugin)) {
					if (import == "imgui.dll") environment.imguiPlugins.push_back(name);
					if (IsDebugVisualCppRuntime(import)) {
						if (!CanLoad(import)) {
							missingDebug.insert(import);
							needsMissingDebugRuntime = true;
						}
					} else if (IsVisualCppRuntime(import) && !CanLoad(import)) {
						missing.insert(import);
						needsMissingRuntime = true;
					}
				}
				if (needsMissingRuntime) environment.pluginsMissingRuntime.push_back(name);
				if (needsMissingDebugRuntime) environment.pluginsMissingDebugRuntime.push_back(name);
			}
			environment.missingRuntimeDlls.assign(missing.begin(), missing.end());
			environment.missingDebugRuntimeDlls.assign(missingDebug.begin(), missingDebug.end());
		}

		std::vector<Module> LoadedModules() {
			std::vector<Module> modules;
			HANDLE const snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
			if (snapshot == INVALID_HANDLE_VALUE) return modules;
			MODULEENTRY32W entry{sizeof(entry)};
			for (BOOL more = Module32FirstW(snapshot, &entry); more; more = Module32NextW(snapshot, &entry)) {
				modules.push_back(Describe(entry.szExePath));
			}
			CloseHandle(snapshot);
			return modules;
		}

		// SC4GraphicsOptions.ini beside the loaded SC4GraphicsOptions.dll, as the plugin reads it.
		std::optional<std::map<std::string, std::string>> ReadGraphicsOptions() {
			HMODULE const module = GetModuleHandleW(L"SC4GraphicsOptions.dll");
			if (module == nullptr) return std::nullopt;
			std::wstring const ini = std::filesystem::path(ModulePath(module)).replace_filename(L"SC4GraphicsOptions.ini");
			std::map<std::string, std::string> values;
			for (wchar_t const *key : {L"EnableIntroVideo", L"PauseGameOnFocusLoss", L"ForceDrawOnScroll", L"Driver",
			                           L"WindowMode", L"ColorDepth", L"WindowWidth", L"WindowHeight"}) {
				wchar_t value[256]{};
				GetPrivateProfileStringW(L"GraphicsOptions", key, L"", value, 256, ini.c_str());
				if (value[0] == L'\0') continue;
				std::string name = Utf8(key);
				for (char &character : name) character = static_cast<char>(tolower(static_cast<unsigned char>(character)));
				values[name] = Utf8(value);
			}
			return values;
		}

		void ReadDriver(Environment &environment) {
			cIGZGraphicSystem2Ptr graphics2;
			cIGZGDriver *const driver = graphics2 ? graphics2->GetGDriver() : nullptr;
			if (driver != nullptr) {
				HMODULE const owner = ModuleAt(*reinterpret_cast<void **>(driver));
				environment.driverIsSCD3D11 = owner != nullptr && owner == ModuleAt(reinterpret_cast<void *>(&Run));
				environment.activeDriverModule = Utf8(ModulePath(owner));
				environment.activeDriverClass = driver->GetGZCLSID();
				environment.activeDriverBuiltIn = owner != nullptr && owner == GetModuleHandleW(nullptr);
			}
			cIGZGraphicSystemPtr graphics;
			if (graphics) {
				cGZDisplayMetrics metrics{};
				graphics->GetGameMetrics(metrics);
				if (metrics.width != 0) environment.gameSize = Size{metrics.width, metrics.height};
				environment.gameFullScreen = graphics->IsFullScreenMode();
			}
		}

		// The sizes Windows offers in 32-bit colour, the same list SCD3D11 gives SC4 for full screen.
		std::vector<Size> DisplayModes() {
			DEVMODEW mode{};
			mode.dmSize = sizeof(mode);
			std::set<std::pair<uint32_t, uint32_t>> sizes;
			for (DWORD index = 0; EnumDisplaySettingsW(nullptr, index, &mode); ++index) {
				if (mode.dmBitsPerPel >= 24) sizes.emplace(mode.dmPelsWidth, mode.dmPelsHeight);
			}
			std::vector<Size> modes;
			for (auto const &[width, height] : sizes) modes.push_back(Size{width, height});
			return modes;
		}

		std::vector<Gpu> Gpus() {
			std::vector<Gpu> gpus;
			Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
			if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return gpus;
			Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
			for (UINT index = 0; SUCCEEDED(factory->EnumAdapters1(index, &adapter)); ++index) {
				DXGI_ADAPTER_DESC1 description{};
				if (FAILED(adapter->GetDesc1(&description)) || (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) continue;
				uint64_t const luid = (static_cast<uint64_t>(static_cast<uint32_t>(description.AdapterLuid.HighPart)) << 32) |
				                      description.AdapterLuid.LowPart;
				gpus.push_back(Gpu{Utf8(description.Description),
				                   static_cast<uint32_t>(description.DedicatedVideoMemory / (1024 * 1024)),
				                   gActiveAdapter == luid});
			}
			return gpus;
		}

		std::vector<Monitor> Monitors() {
			// Windows' own names for the monitors, such as DELL U2720Q, by GDI device name.
			std::map<std::wstring, std::wstring> names;
			UINT32 pathCount = 0, modeCount = 0;
			if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) == ERROR_SUCCESS) {
				std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
				std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
				if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(),
				                       nullptr) == ERROR_SUCCESS) {
					for (UINT32 index = 0; index < pathCount; ++index) {
						DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
						source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
						                 paths[index].sourceInfo.adapterId, paths[index].sourceInfo.id};
						DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
						target.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(target),
						                 paths[index].targetInfo.adapterId, paths[index].targetInfo.id};
						if (DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS &&
						    DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS &&
						    target.monitorFriendlyDeviceName[0] != L'\0') {
							names[source.viewGdiDeviceName] = target.monitorFriendlyDeviceName;
						}
					}
				}
			}

			struct Context {
				std::map<std::wstring, std::wstring> const &names;
				HMONITOR used;
				std::vector<Monitor> monitors;
			} context{names, gGameWindow != nullptr && IsWindow(gGameWindow)
				                 ? MonitorFromWindow(gGameWindow, MONITOR_DEFAULTTONULL) : nullptr, {}};
			EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL {
				auto &context = *reinterpret_cast<Context *>(data);
				MONITORINFOEXW info{};
				info.cbSize = sizeof(info);
				if (!GetMonitorInfoW(monitor, &info)) return TRUE;
				Monitor entry;
				auto const name = context.names.find(info.szDevice);
				entry.name = Utf8(name != context.names.end() ? name->second : std::wstring(info.szDevice));
				// The mode in real pixels. The monitor rectangle is scaled, since SC4 is not DPI-aware.
				DEVMODEW mode{};
				mode.dmSize = sizeof(mode);
				if (EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode)) {
					entry.size = Size{mode.dmPelsWidth, mode.dmPelsHeight};
					entry.refreshHz = mode.dmDisplayFrequency;
				}
				entry.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
				entry.inUse = monitor == context.used;
				context.monitors.push_back(entry);
				return TRUE;
			}, reinterpret_cast<LPARAM>(&context));
			return context.monitors;
		}

		// SC4's render properties (the object at 0x00B43CC4) keep their bools in a vector at +0x0C, 0x20 apart, and
		// their ints in one at +0x18, 0x28 apart, each value 0x1C into its entry. CreateOccupantShadow reads
		// kShadowQuality (int 12) this way at 0x0049132C, and DrawOverlays kRenderShadows (bool 9) at 0x00739338.
		// Only for game version 1.1.641.
		bool ReadShadowSettings(ShadowSettings &settings) {
#if defined(_MSC_VER)
			__try {
				uint8_t const *const *const properties = *reinterpret_cast<uint8_t const *const *const *>(0x00B43CC4);
				if (properties == nullptr) return false;
				uint8_t const *const bools = properties[0x0C / sizeof(void *)];
				uint8_t const *const boolsEnd = properties[0x10 / sizeof(void *)];
				uint8_t const *const ints = properties[0x18 / sizeof(void *)];
				uint8_t const *const intsEnd = properties[0x1C / sizeof(void *)];
				if (bools == nullptr || ints == nullptr || boolsEnd - bools < 15 * 0x20 || intsEnd - ints < 13 * 0x28)
					return false;
				settings.quality = *reinterpret_cast<int32_t const *>(ints + 12 * 0x28 + 0x1C);
				settings.shadows = bools[9 * 0x20 + 0x1C] != 0;
				settings.floraShadows = bools[14 * 0x20 + 0x1C] != 0;
				settings.pointSampling = bools[5 * 0x20 + 0x1C] != 0;
				settings.bilinear = bools[6 * 0x20 + 0x1C] != 0;
				return true;
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				return false;
			}
#else
			return false;
#endif
		}

		// The flag the 4GB patch sets in the exe's header.
		bool IsLargeAddressAware() {
			auto const base = reinterpret_cast<uint8_t const *>(GetModuleHandleW(nullptr));
			auto const headers = reinterpret_cast<IMAGE_NT_HEADERS32 const *>(
				base + reinterpret_cast<IMAGE_DOS_HEADER const *>(base)->e_lfanew);
			return (headers->FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE) != 0;
		}

		// Wine exports its version from its ntdll, which Windows' own does not.
		void ReadWine(Environment &environment) {
			HMODULE const ntdll = GetModuleHandleW(L"ntdll.dll");
			if (ntdll == nullptr) return;
			auto const version = reinterpret_cast<char const *(__cdecl *)()>(
				reinterpret_cast<void *>(GetProcAddress(ntdll, "wine_get_version")));
			if (version == nullptr) return;
			environment.wineVersion = version();
			auto const host = reinterpret_cast<void(__cdecl *)(char const **, char const **)>(
				reinterpret_cast<void *>(GetProcAddress(ntdll, "wine_get_host_version")));
			char const *system = nullptr, *release = nullptr;
			if (host != nullptr) host(&system, &release);
			if (system != nullptr) environment.wineHost = system;
		}

		// SCD3D11.ini read the way Settings reads it.
		void ReadIni(Environment &environment) {
			std::filesystem::path const path = FileSystem::GetDllIniFilePath();
			std::error_code error;
			if (!std::filesystem::exists(path, error)) return;
			try {
				IniReader const reader(path);
				std::optional<IniSection> const section = reader.get_section_optional("SCD3D11");
				if (!section) {
					environment.iniWithoutSection = true;
					return;
				}
				for (auto const &[key, value] : *section) environment.iniKeys.push_back(key);
				std::sort(environment.iniKeys.begin(), environment.iniKeys.end());
			} catch (std::exception const &failure) {
				environment.iniError = failure.what();
			}
		}

		Environment Collect(cIGZCmdLine *commandLine) {
			Environment environment;
			if (commandLine != nullptr) {
				for (uint32_t index = 1; index < commandLine->argc(); ++index) {
					char const *const argument = commandLine->argv(static_cast<int32_t>(index));
					if (argument != nullptr) environment.arguments.emplace_back(argument);
				}
			}
			environment.rawCommandLine = GetCommandLineA();
			std::filesystem::path userFolder;
			for (std::string const &argument : environment.arguments) {
				if (_strnicmp(argument.c_str(), "-UserDir:", 9) != 0) continue;
				// SC4's arguments are in the ANSI code page, which is what a narrow path expects.
				std::string folder = argument.substr(9);
				std::erase(folder, '"');
				userFolder = folder;
				std::error_code error;
				environment.userDirMissing = !folder.empty() && !std::filesystem::exists(userFolder, error);
			}
			wchar_t *documents = nullptr;
			if (userFolder.empty() && SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &documents))) {
				userFolder = std::filesystem::path(documents) / L"SimCity 4";
			}
			CoTaskMemFree(documents);

			environment.modules = LoadedModules();
			ReadPlugins(environment, userFolder);
			std::filesystem::path const apps = std::filesystem::path(ModulePath(nullptr)).parent_path();
			for (wchar_t const *name : {L"dxgi.dll", L"d3d11.dll", L"ddraw.dll", L"d3dimm.dll", L"d3d8.dll", L"d3d9.dll",
			                            L"opengl32.dll", L"imgui.dll"}) {
				std::error_code error;
				if (std::filesystem::exists(apps / name, error)) environment.appsFiles.push_back(Describe(apps / name));
			}
			// DxWrapper loads through a stub named after a Windows DLL that SimCity 4.exe imports.
			for (wchar_t const *name : {L"dxwrapper.dll", L"winmm.dll", L"dsound.dll", L"version.dll", L"msvfw32.dll",
			                            L"wsock32.dll", L"dinput.dll"}) {
				std::error_code error;
				if (std::filesystem::exists(apps / name, error)) environment.appsFiles.push_back(Describe(apps / name));
			}
			for (wchar_t const *name : {L"dxwrapper.ini", L"dgVoodoo.conf", L"dgVoodooCpl.exe"}) {
				std::error_code error;
				if (std::filesystem::exists(apps / name, error)) environment.appsLeftovers.push_back(Utf8(name));
			}

			wchar_t layer[512]{};
			if (GetEnvironmentVariableW(L"__COMPAT_LAYER", layer, 512) < 512) environment.compatibilityLayer = Utf8(layer);
			std::wstring const exe = ModulePath(nullptr);
			environment.exePath = Utf8(exe);
			// The 64-bit view, which is where Explorer's Properties dialog writes.
			for (auto const [root, value] : {std::pair{HKEY_CURRENT_USER, &environment.compatibilityLayerUser},
			                                  std::pair{HKEY_LOCAL_MACHINE, &environment.compatibilityLayerAllUsers}}) {
				HKEY key = nullptr;
				if (RegOpenKeyExW(root, L"Software\\Microsoft\\Windows NT\\CurrentVersion\\AppCompatFlags\\Layers", 0,
				                  KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) continue;
				wchar_t text[512]{};
				DWORD type = 0;
				DWORD size = sizeof(text) - sizeof(wchar_t);
				if (RegQueryValueExW(key, exe.c_str(), nullptr, &type, reinterpret_cast<BYTE *>(text), &size) ==
				    ERROR_SUCCESS && type == REG_SZ) {
					*value = Utf8(text);
				}
				RegCloseKey(key);
			}
			environment.optionsApi = OptionsApi::Installed();
			environment.chosenRenderer = OptionsApi::ChosenRenderer();
			// SC4 Options API takes SC4GraphicsOptions' hook away as it loads, so that INI changes nothing.
			if (!environment.optionsApi) environment.graphicsOptions = ReadGraphicsOptions();

			environment.displayModes = DisplayModes();
			environment.screenModeWarning = gScreenModeWarning;
			environment.startFailure = gStartFailure;
			environment.softwareRetryFailed = gSoftwareRetryFailed;
			environment.screen = Size{static_cast<uint32_t>(GetSystemMetrics(SM_CXSCREEN)),
			                          static_cast<uint32_t>(GetSystemMetrics(SM_CYSCREEN))};
			environment.gameVersion641 = IsGameVersion641();
			wchar_t windowsFolder[MAX_PATH]{};
			if (GetWindowsDirectoryW(windowsFolder, MAX_PATH) != 0) environment.windowsFolder = Utf8(windowsFolder);
			ReadDriver(environment);
			environment.gpus = Gpus();
			environment.gpuSystemDefault = Settings::Get().gpu.systemDefault;
			environment.gpuNumber = Settings::Get().gpu.number;
			environment.monitors = Monitors();
			environment.largeAddressAware = IsLargeAddressAware();
			environment.liveShadows = Settings::Get().liveShadows;
			environment.liveShadowHooks = LiveShadowHooks::Enabled();
			environment.shadowRegistry = ShadowRegistry::Enabled();
			ShadowSettings shadowSettings;
			if (environment.gameVersion641 && ReadShadowSettings(shadowSettings)) environment.shadowSettings = shadowSettings;
			ReadWine(environment);
			ReadIni(environment);
			for (Settings::Rejection const &rejection : Settings::Rejected()) {
				environment.rejectedSettings.push_back({rejection.name, rejection.value, rejection.source});
			}
			// Before v0.3 the log went next to the Plugins folder holding SCD3D11.dll.
			std::filesystem::path const plugins = std::filesystem::path(ModulePath(ModuleAt(reinterpret_cast<void *>(&Run)))).parent_path();
			std::error_code error;
			environment.oldLogLeftOver = std::filesystem::exists(plugins.parent_path() / L"SC4D3D11.log", error);
			return environment;
		}

		constexpr uint32_t kSC4MessagePostRegionInit = 0xCBB5BB45;
		constexpr char kLatestReleaseUrl[] = "https://api.github.com/repos/caspervg/scd3d11/releases/latest";
		constexpr char kReleasesPage[] = "https://github.com/caspervg/scd3d11/releases";

		// Shows the doctor's problems in SC4's own dialog when the region view first opens, then offers the
		// releases page when a newer SCD3D11 is out. Players see both in any window mode. It lives as long as
		// the game, so it does not count references.
		class ProblemDialog final : public cIGZMessageTarget2 {
		public:
			bool QueryInterface(uint32_t riid, void **object) override {
				if (riid != GZIID_cIGZUnknown && riid != static_cast<uint32_t>(GZCLSID::kcIGZMessageTarget2)) {
					*object = nullptr;
					return false;
				}
				*object = static_cast<cIGZMessageTarget2 *>(this);
				return true;
			}

			uint32_t AddRef() override { return 1; }
			uint32_t Release() override { return 1; }

			bool DoMessage(cIGZMessage2 *message) override {
				if (message == nullptr || message->GetType() != kSC4MessagePostRegionInit) return true;
				std::string text, notice;
				{
					std::lock_guard<std::mutex> const lock(mutex);
					if (shown) return true;
					shown = true;
					// SC4's dialog shows about five lines without scrolling, so this stays compact.
					for (std::string const &problem : problems) text += problem + "\n";
					notice = update;
				}
				if (!text.empty()) {
					text += "Details in Logs\\SCD3D11.log. DoctorDialog=off hides this.";
					SC4NotificationDialog::ShowDialog(cRZBaseString(text.c_str()), cRZBaseString("SCD3D11"));
				}
				if (!notice.empty() && IsGameVersion641()) {
					// SC4's own two-button dialog. It waits for a click and returns true for the first button.
					using ShowConfirmation = bool(__cdecl *)(cIGZString const &caption, cIGZString const &message,
					                                         cIGZString const *confirmLabel, cIGZString const *cancelLabel);
					cRZBaseString const download("Download"), later("Later");
					if (reinterpret_cast<ShowConfirmation>(0x78DFF0)(cRZBaseString("Update available"),
					                                                 cRZBaseString(notice.c_str()), &download, &later)) {
						ShellExecuteA(nullptr, "open", kReleasesPage, nullptr, nullptr, SW_SHOWNORMAL);
					}
				}
				return true;
			}

			void AddProblem(std::string const &problem) {
				std::lock_guard<std::mutex> const lock(mutex);
				problems.push_back(problem);
			}

			// The update check runs on its own thread and may finish after the region opened. Then only
			// the log has it.
			void SetUpdate(std::string const &notice) {
				std::lock_guard<std::mutex> const lock(mutex);
				update = notice;
			}

		private:
			std::mutex mutex;
			std::vector<std::string> problems;
			std::string update;
			bool shown = false;
		};

		ProblemDialog gProblemDialog;

		// The reply to a GET, or nothing when it fails. WinINet is the HTTP library SC4 itself loads, and it
		// follows the player's Windows proxy settings.
		std::optional<std::string> Fetch(char const *url, std::string const &agent) {
			HINTERNET const session = InternetOpenA(agent.c_str(), INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
			if (session == nullptr) return std::nullopt;
			DWORD timeout = 3000;
			for (DWORD option : {INTERNET_OPTION_CONNECT_TIMEOUT, INTERNET_OPTION_SEND_TIMEOUT, INTERNET_OPTION_RECEIVE_TIMEOUT}) {
				InternetSetOptionA(session, option, &timeout, sizeof(timeout));
			}
			std::optional<std::string> body;
			HINTERNET const request = InternetOpenUrlA(
				session, url, "Accept: application/vnd.github+json\r\n", static_cast<DWORD>(-1),
				INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_NO_COOKIES | INTERNET_FLAG_NO_UI |
				INTERNET_FLAG_SECURE, 0);
			if (request != nullptr) {
				DWORD status = 0, size = sizeof(status);
				if (HttpQueryInfoA(request, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &status, &size, nullptr) &&
				    status == 200) {
					std::string text;
					char buffer[4096];
					DWORD read = 0;
					while (text.size() < (1u << 20) && InternetReadFile(request, buffer, sizeof(buffer), &read) && read != 0) {
						text.append(buffer, read);
					}
					body = std::move(text);
				}
				InternetCloseHandle(request);
			}
			InternetCloseHandle(session);
			return body;
		}

		std::string Today() {
			SYSTEMTIME time{};
			GetLocalTime(&time);
			char text[16];
			sprintf_s(text, "%04u-%02u-%02u", time.wYear, time.wMonth, time.wDay);
			return text;
		}

		// Asks GitHub for the latest release at most once a day. SCD3D11-update.txt in the Logs folder
		// keeps the day of the last answer and the version it named. Runs on its own thread, so a slow or
		// missing connection never holds up the game.
		void CheckForUpdate() {
			try {
				std::string const installed = Describe(ModulePath(ModuleAt(reinterpret_cast<void *>(&Run)))).version;
				if (installed.empty() || installed == "0.0.0.0") {
					Log(LogCategory::Doctor, "update check: skipped for a development build");
					return;
				}
				std::filesystem::path const stamp = LogDirectory() / L"SCD3D11-update.txt";
				std::string day, latest;
				std::ifstream(stamp) >> day >> latest;
				bool const asked = day != Today() || latest.empty();
				if (asked) {
					std::optional<std::string> const reply = Fetch(kLatestReleaseUrl, "SCD3D11/" + installed);
					latest = reply ? ReleaseVersion(*reply) : std::string();
					if (latest.empty()) {
						Log(LogCategory::Doctor, "update check: GitHub could not be reached, trying again next start");
						return;
					}
					std::ofstream(stamp) << Today() << ' ' << latest << '\n';
				}
				if (!IsNewer(latest, installed)) {
					Log(LogCategory::Doctor, "update check: this is the latest release (%s)", VersionLabel(latest).c_str());
					return;
				}
				Log(LogCategory::Doctor, "update check: SCD3D11 %s is out, you have %s. Get it from %s.",
				    VersionLabel(latest).c_str(), VersionLabel(installed).c_str(), kReleasesPage);
				// The dialog comes with GitHub's answer, so at most once a day. The log has it every start.
				if (!asked) return;
				gProblemDialog.SetUpdate("SCD3D11 " + VersionLabel(latest) + " is out, you have " +
				                         VersionLabel(installed) + ".\nPlease update, as older versions are not supported.");
			} catch (std::exception const &error) {
				Log(LogCategory::Doctor, "update check failed: %s", error.what());
			}
		}

		std::string Label(Module const &module) {
			if (module.product.empty() && module.version.empty()) return "no version info";
			return module.product + (module.product.empty() || module.version.empty() ? "" : " ") + VersionLabel(module.version);
		}

		// The driver, the screen and the DLLs the checks know about, with their versions, so every log
		// says what a player runs. Doctor=on adds every other DLL and setting the checks looked at.
		void LogInventory(Environment const &environment, bool everything) {
			if (everything) {
				Log(LogCategory::Doctor, "command line as Windows passed it: %s", environment.rawCommandLine.c_str());
				if (!environment.compatibilityLayer.empty()) {
					Log(LogCategory::Doctor, "compatibility layers: %s (this user: %s, all users: %s)",
					    environment.compatibilityLayer.c_str(), environment.compatibilityLayerUser.c_str(),
					    environment.compatibilityLayerAllUsers.c_str());
				}
			}
			Log(LogCategory::Doctor, "driver in use: %s", environment.activeDriverModule.empty()
				                                              ? "unknown" : environment.activeDriverModule.c_str());
			if (environment.gameSize) {
				Log(LogCategory::Doctor, "game screen: %ux%u %s", environment.gameSize->width,
				    environment.gameSize->height, environment.gameFullScreen ? "full screen" : "windowed");
			}
			for (Module const &module : environment.modules) {
				if (!everything && !IsWatched(module.path)) continue;
				Log(LogCategory::Doctor, "loaded: %s (%s)", module.path.c_str(), Label(module).c_str());
			}
			for (Module const &file : environment.appsFiles) {
				Log(LogCategory::Doctor, "in Apps: %s (%s)", file.path.c_str(), Label(file).c_str());
			}
			if (everything && environment.graphicsOptions) {
				for (auto const &[key, value] : *environment.graphicsOptions) {
					Log(LogCategory::Doctor, "SC4GraphicsOptions.ini %s=%s", key.c_str(), value.c_str());
				}
			}
		}
	}

	void SetActiveDevice(uint64_t adapterLuid, void *window) {
		gActiveAdapter = adapterLuid;
		gGameWindow = static_cast<HWND>(window);
	}

	void NoteStartFailure(long result, bool fatal) {
		char text[128];
		if (result == DXGI_ERROR_UNSUPPORTED) sprintf_s(text, "Your graphics card or its driver is too old for Direct3D 11.");
		else sprintf_s(text, "Direct3D 11 did not start (error 0x%08lX).", static_cast<unsigned long>(result));
		gStartFailure = text;
		// Not in a test host.
		if (!fatal || !IsGameVersion641()) return;
		// With the marker, the next start stays in software mode and the doctor gives this reason.
		std::ofstream(LogDirectory() / kSoftwareMarker) << text;
		if (!Settings::Get().doctorDialog) return;
		// SC4 Options API asks for the chosen renderer at every start, so SC4 does not stay on its software
		// driver. Its Graphic Options window is where another renderer is chosen, and a -d switch starts
		// the game without its choice.
		std::string const message =
			gStartFailure + (OptionsApi::ChosenRenderer() == OptionsAPIRenderer::DirectX11
				                 ? "\n\nSC4 Options API asks for SCD3D11 again at the next start. To use another "
				                   "renderer, start the game once with -d:Software and choose it in the Graphic "
				                   "Options window."
				                 : "\n\nSimCity 4 will use its software driver. To try SCD3D11 again, start the "
				                   "game once with -d:DirectX.");
		MessageBoxA(nullptr, message.c_str(), "SCD3D11", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
	}

	void LeaveSoftwareMode() {
		if (!IsGameVersion641()) return;
		cISC4AppPtr app;
		SC4Preferences *const preferences = app ? app->GetPreferences() : nullptr;
		// SC4's saved choice: 0 is software, 1 is hardware (read at 0x0044CE40).
		if (preferences == nullptr || preferences->videoPreferences.driverType != 0) return;
		// SC4 Options API asks SC4 for the renderer chosen in its Graphic Options window at every start, so
		// software is the player's choice there. Switching it back would also undo Legacy Hardware.
		OptionsAPIRenderer const chosen = OptionsApi::ChosenRenderer();
		if (chosen != OptionsAPIRenderer::None) {
			Log(LogCategory::Doctor, "SC4 Options API asked for %s, so SC4 stays in software mode",
			    OptionsApi::RendererName(chosen));
			return;
		}
		// A -d switch or SC4GraphicsOptions picks the driver, so software can be the player's choice.
		// SC4 Options API leaves SC4GraphicsOptions out, so its INI picks nothing then.
		cIGZFrameWork *const framework = RZGetFrameWork();
		cIGZCmdLine *const commandLine = framework != nullptr ? framework->CommandLine() : nullptr;
		for (uint32_t index = 1; commandLine != nullptr && index < commandLine->argc(); ++index) {
			char const *const argument = commandLine->argv(static_cast<int32_t>(index));
			if (argument != nullptr && _strnicmp(argument, "-d:", 3) == 0) return;
		}
		if (auto const options = OptionsApi::Installed() ? std::nullopt : ReadGraphicsOptions()) {
			auto const driver = options->find("driver");
			if (driver != options->end() && !driver->second.empty()) return;
		}

		std::filesystem::path const marker = LogDirectory() / kSoftwareMarker;
		std::error_code error;
		if (std::filesystem::exists(marker, error)) {
			// A second try could fail the same way, and then the game would never start.
			std::ifstream file(marker);
			std::getline(file, gStartFailure);
			gSoftwareRetryFailed = true;
			Log(LogCategory::Doctor, "SC4 is in software mode and SCD3D11 could not start last time, so it stays there");
			return;
		}
		cIGZGraphicSystem2Ptr graphics2;
		// Without the marker there is no guard against a start that fails each time.
		if (!graphics2 || !std::ofstream(marker)) return;
		// SC4 picks its driver after it has loaded them all (cGZGraphicSystem::LoadAllDrivers, 0x009904D0).
		graphics2->SetDefaultDriverClassID(0xBADB6906);
		preferences->videoPreferences.driverType = 1;
		Log(LogCategory::Doctor, "SC4 was in software mode after a failed start, switched it back to SCD3D11");
	}

	void CheckRequestedScreenMode() {
		cIGZGraphicSystemPtr graphics;
		if (!graphics) return;
		cGZDisplayMetrics requested{};
		graphics->GetGameMetrics(requested);
		bool const fullScreen = graphics->IsFullScreenMode();
		Log(LogCategory::Doctor, "SC4 asks for %ux%u in %u-bit colour, %s", requested.width, requested.height,
		    requested.bitDepth, fullScreen ? "full screen" : "in a window");
		// SC4 turns a window into full screen after this check when its colour depth differs from the
		// desktop's or it is larger than the desktop (cGZGraphicSystem::Init, 0x00990880).
		bool forced = false;
		if (!fullScreen) {
			HDC const screen = GetDC(nullptr);
			uint32_t const desktopDepth =
				screen != nullptr ? static_cast<uint32_t>(GetDeviceCaps(screen, BITSPIXEL) * GetDeviceCaps(screen, PLANES))
				                  : 32;
			if (screen != nullptr) ReleaseDC(nullptr, screen);
			uint32_t const desktopWidth = static_cast<uint32_t>(GetSystemMetrics(SM_CXSCREEN));
			uint32_t const desktopHeight = static_cast<uint32_t>(GetSystemMetrics(SM_CYSCREEN));
			if (requested.bitDepth != desktopDepth && (desktopDepth == 16 || desktopDepth == 24 || desktopDepth == 32)) {
				cGZDisplayMetrics wanted = requested;
				wanted.bitDepth = desktopDepth;
				if (graphics->PreInitSetDesiredGameResolution(wanted)) {
					Log(LogCategory::Doctor, "using the desktop's %u-bit colour so the window stays a window", desktopDepth);
					requested = wanted;
				}
			}
			if (requested.bitDepth == desktopDepth && requested.width <= desktopWidth && requested.height <= desktopHeight) {
				return;
			}
			Log(LogCategory::Doctor, "the window does not fit the %ux%u desktop, so SC4 makes it full screen",
			    desktopWidth, desktopHeight);
			forced = true;
		}

		// A size from -r, SC4GraphicsOptions or SC4 Options API is the player's choice. Without one, SC4 uses
		// the size it saved last time, 1024x768 at first, where the screen's own size is what a player
		// expects. SC4 Options API's Graphic Options window saves the size in SC4's own preferences, and it
		// starts a first game at the screen's size itself.
		bool const optionsApi = OptionsApi::Installed();
		bool sizeGiven = optionsApi || GetModuleHandleW(L"SC4GraphicsOptions.dll") != nullptr;
		cIGZFrameWork *const framework = RZGetFrameWork();
		cIGZCmdLine *const commandLine = framework != nullptr ? framework->CommandLine() : nullptr;
		for (uint32_t index = 1; commandLine != nullptr && index < commandLine->argc(); ++index) {
			char const *const argument = commandLine->argv(static_cast<int32_t>(index));
			sizeGiven |= argument != nullptr && (argument[0] == '-') && (argument[1] == 'r' || argument[1] == 'R') &&
			             (isdigit(static_cast<unsigned char>(argument[2])) || argument[2] == ':');
		}
		std::vector<Size> const modes = DisplayModes();
		bool const offered = requested.bitDepth == 32 && ScreenOffers(modes, requested.width, requested.height);
		if (offered && (sizeGiven || forced)) return;

		DEVMODEW current{};
		current.dmSize = sizeof(current);
		if (!EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &current)) return;
		cGZDisplayMetrics wanted = requested;
		wanted.width = current.dmPelsWidth;
		wanted.height = current.dmPelsHeight;
		wanted.bitDepth = 32;
		if (wanted.width == requested.width && wanted.height == requested.height && requested.bitDepth == 32) return;
		bool const changed = graphics->PreInitSetDesiredGameResolution(wanted);
		// Otherwise SC4 opens a window as large as the desktop.
		if (changed && forced) graphics->PreInitSetWindowedMode(false);
		if (offered) {
			Log(LogCategory::Doctor, "full screen without a size: %s the screen's own %ux%u instead of SC4's saved %ux%u",
			    changed ? "using" : "could not switch to", wanted.width, wanted.height, requested.width, requested.height);
			return;
		}

		if (changed && wanted.width == requested.width && wanted.height == requested.height) {
			Log(LogCategory::Doctor, "using 32-bit colour instead of %u-bit", requested.bitDepth);
			return;
		}

		char what[64], result[96];
		sprintf_s(what, forced ? "A %ux%u window does not fit on your desktop" : "Your screen cannot show %ux%u full screen",
		          requested.width, requested.height);
		if (changed) sprintf_s(result, "the game runs full screen at %ux%u", wanted.width, wanted.height);
		else sprintf_s(result, "the picture is stretched to fit the screen");
		char text[512];
		sprintf_s(text, "%s, so %s. To pick another size, use %s. Your screen offers %s.", what, result,
		          optionsApi ? "the Graphic Options window" : "-r with -CustomResolution:enabled, or SC4GraphicsOptions.ini",
		          LargestSizes(modes).c_str());
		Log(LogCategory::Doctor, "%ux%u is not offered: %s", requested.width, requested.height, result);
		gScreenModeWarning = text;
	}

	void Run(cIGZCmdLine *commandLine) {
		try {
			Environment const environment = Collect(commandLine);
			if (environment.driverIsSCD3D11.value_or(false)) {
				std::error_code error;
				std::filesystem::remove(LogDirectory() / kSoftwareMarker, error);
			}
			LogInventory(environment, Settings::Get().doctor);
			std::vector<Finding> const findings = Diagnose(environment);
			unsigned counts[3]{};
			for (Finding const &finding : findings) {
				static char const *const kLabels[] = {"note", "warning", "problem"};
				unsigned const index = static_cast<unsigned>(finding.severity);
				++counts[index];
				Log(LogCategory::Doctor, "%s: %s", kLabels[index], finding.text.c_str());
				if (finding.severity == Severity::Problem) gProblemDialog.AddProblem(finding.text);
			}
			cIGZMessageServer2Ptr messageServer;
			if (Settings::Get().doctorDialog && (counts[2] != 0 || Settings::Get().updateCheck) && messageServer) {
				messageServer->AddNotification(&gProblemDialog, kSC4MessagePostRegionInit);
			}
			Log(LogCategory::Doctor, "%u problems, %u warnings, %u notes%s", counts[2], counts[1], counts[0],
			    Settings::Get().doctor ? "" : " (Doctor=on also lists every DLL it looked at)");
			if (Settings::Get().updateCheck) std::thread(CheckForUpdate).detach();
		} catch (std::exception const &error) {
			Log(LogCategory::Doctor, "could not finish: %s", error.what());
		}
	}
}
