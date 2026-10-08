#pragma once
namespace DlssStereo {
// Requires an initialized MinHook instance and the exact supported executable.
bool Install(void* executable, void(*log)(const char*));
}
