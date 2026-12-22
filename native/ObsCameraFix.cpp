// Makes the OBS Virtual Camera work in AIR.
//
// OBS offers its picture as NV12, I420 and YUY2. AIR always selects the first one, NV12, which it
// cannot connect to its own video display, so no frames arrive:
// https://github.com/airsdk/Adobe-Runtime-Support/issues/2567
//
// The OBS camera is a COM object that Windows loads into this process. install() replaces one entry
// in that object's function table, IAMStreamConfig::SetFormat, with a version that asks for YUY2
// whenever AIR asks for NV12. Only the memory of this process changes, never the OBS files, and
// other cameras are not touched.

#include <windows.h>
#include <dshow.h>
#include <dvdmedia.h>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include "FlashRuntimeExtensions.h"

namespace {

// {A3FCE0F5-3493-419F-958A-ABA1250EC20B}
const CLSID CLSID_ObsVirtualCamera =
	{0xA3FCE0F5, 0x3493, 0x419F, {0x95, 0x8A, 0xAB, 0xA1, 0x25, 0x0E, 0xC2, 0x0B}};

// IUnknown has 3 functions, and SetFormat is the first one of IAMStreamConfig
const int SET_FORMAT_SLOT = 3;

typedef HRESULT(STDMETHODCALLTYPE *SetFormatFn)(IAMStreamConfig *, AM_MEDIA_TYPE *);

SetFormatFn originalSetFormat = nullptr;
volatile LONG changedFormats = 0;

HRESULT STDMETHODCALLTYPE setFormatHook(IAMStreamConfig *self, AM_MEDIA_TYPE *type)
{
	if (!type || type->subtype != MEDIASUBTYPE_NV12 || type->formattype != FORMAT_VideoInfo ||
	    !type->pbFormat || type->cbFormat < sizeof(VIDEOINFOHEADER))
		return originalSetFormat(self, type);

	// change a copy: the original belongs to AIR, and OBS makes its own copy during the call
	BYTE *format = static_cast<BYTE *>(malloc(type->cbFormat));
	if (!format)
		return originalSetFormat(self, type);
	memcpy(format, type->pbFormat, type->cbFormat);

	BITMAPINFOHEADER &bmi = reinterpret_cast<VIDEOINFOHEADER *>(format)->bmiHeader;
	bmi.biCompression = MEDIASUBTYPE_YUY2.Data1;
	bmi.biPlanes = 1;
	bmi.biBitCount = 16;
	bmi.biSizeImage = static_cast<DWORD>(bmi.biWidth) * static_cast<DWORD>(abs(bmi.biHeight)) * 2;

	AM_MEDIA_TYPE yuy2 = *type;
	yuy2.subtype = MEDIASUBTYPE_YUY2;
	yuy2.lSampleSize = bmi.biSizeImage;
	yuy2.pbFormat = format;

	HRESULT hr = originalSetFormat(self, &yuy2);
	free(format);

	if (SUCCEEDED(hr))
		InterlockedIncrement(&changedFormats);
	return hr;
}

// the module that an address belongs to, kept loaded until the process ends
bool pinObsModule(void *address)
{
	HMODULE module = nullptr;
	wchar_t path[MAX_PATH] = {};
	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				static_cast<LPCWSTR>(address), &module) ||
	    !GetModuleFileNameW(module, path, MAX_PATH - 1))
		return false;

	const wchar_t *name = wcsrchr(path, L'\\');
	if (_wcsnicmp(name ? name + 1 : path, L"obs-virtualcam-module", 21) != 0)
		return false;

	return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
				  static_cast<LPCWSTR>(address), &module) != FALSE;
}

const char *hookStreamConfig(IAMStreamConfig *config)
{
	void **table = *reinterpret_cast<void ***>(config);
	void **slot = table + SET_FORMAT_SLOT;

	// both must be OBS's own, so that an unknown camera or another program's hook is left alone
	if (!pinObsModule(table) || !pinObsModule(*slot))
		return "unknownCamera";

	DWORD protection;
	if (!VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &protection))
		return "protected";

	originalSetFormat = reinterpret_cast<SetFormatFn>(*slot);
	InterlockedExchangePointer(slot, reinterpret_cast<void *>(&setFormatHook));
	VirtualProtect(slot, sizeof(void *), protection, &protection);
	return "installed";
}

const char *install()
{
	if (originalSetFormat)
		return "installed";

	// S_FALSE also has to be balanced; RPC_E_CHANGED_MODE means COM is already running
	HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
	const char *result = "noCamera";

	IBaseFilter *filter = nullptr;
	if (SUCCEEDED(CoCreateInstance(CLSID_ObsVirtualCamera, nullptr, CLSCTX_INPROC_SERVER, IID_IBaseFilter,
				       reinterpret_cast<void **>(&filter)))) {
		result = "unknownCamera";
		IEnumPins *pins = nullptr;
		if (SUCCEEDED(filter->EnumPins(&pins))) {
			IPin *pin = nullptr;
			while (!originalSetFormat && pins->Next(1, &pin, nullptr) == S_OK) {
				IAMStreamConfig *config = nullptr;
				if (SUCCEEDED(pin->QueryInterface(IID_IAMStreamConfig,
								  reinterpret_cast<void **>(&config)))) {
					result = hookStreamConfig(config);
					config->Release();
				}
				pin->Release();
			}
			pins->Release();
		}
		filter->Release();
	}

	if (SUCCEEDED(init))
		CoUninitialize();
	return result;
}

FREObject freInstall(FREContext, void *, uint32_t, FREObject[])
{
	const char *status = install();
	FREObject result = nullptr;
	FRENewObjectFromUTF8(static_cast<uint32_t>(strlen(status) + 1), reinterpret_cast<const uint8_t *>(status),
			     &result);
	return result;
}

FREObject freChangedFormats(FREContext, void *, uint32_t, FREObject[])
{
	FREObject result = nullptr;
	FRENewObjectFromInt32(changedFormats, &result);
	return result;
}

const FRENamedFunction functions[] = {
	{reinterpret_cast<const uint8_t *>("install"), nullptr, &freInstall},
	{reinterpret_cast<const uint8_t *>("changedFormats"), nullptr, &freChangedFormats},
};

void contextInitializer(void *, const uint8_t *, FREContext, uint32_t *count, const FRENamedFunction **list)
{
	*count = ARRAYSIZE(functions);
	*list = functions;
}

void contextFinalizer(FREContext) {}

} // namespace

extern "C" {

// The change stays until the process ends: the camera may still be in use when a context goes away.
__declspec(dllexport) void ObsCameraFixInitializer(void **data, FREContextInitializer *init, FREContextFinalizer *fin)
{
	HMODULE self;
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
			   reinterpret_cast<LPCWSTR>(&install), &self);
	*data = nullptr;
	*init = &contextInitializer;
	*fin = &contextFinalizer;
}

__declspec(dllexport) void ObsCameraFixFinalizer(void *) {}
}
