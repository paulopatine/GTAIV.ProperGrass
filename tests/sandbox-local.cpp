// Test helper for tests\sandbox-test.ps1 only, never part of a release. GTA IV refuses to start in a remote desktop session and the
// window of a Windows Sandbox is one: this .asi answers "no" when the game asks Windows about it.
#include <windows.h>
static int(WINAPI* oMetrics)(int) = GetSystemMetrics;
static int WINAPI hMetrics(int index) { return index == SM_REMOTESESSION ? 0 : oMetrics(index); }
BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID)
{
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    BYTE* base = (BYTE*)GetModuleHandleA(NULL);
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    const void* real = (const void*)GetProcAddress(GetModuleHandleA("user32.dll"), "GetSystemMetrics");
    for (const IMAGE_IMPORT_DESCRIPTOR* d = (const IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); dir.Size && d->Name; d++)
        for (void** f = (void**)(base + d->FirstThunk); *f; f++) if (*f == real) {
            DWORD old; VirtualProtect(f, sizeof *f, PAGE_READWRITE, &old); *f = (void*)&hMetrics; VirtualProtect(f, sizeof *f, old, &old);
        }
    return TRUE;
}
