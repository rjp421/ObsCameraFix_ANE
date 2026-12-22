// Makes the OBS Virtual Camera work in AIR.
//
// OBS offers its picture as NV12, I420 and YUY2. AIR always selects the first one, NV12, which it
// cannot connect to its own video display, so no frames arrive:
// https://github.com/airsdk/Adobe-Runtime-Support/issues/2567
//
// The OBS camera is a COM object that Windows loads into this process. install() replaces one entry
// in that object's function table, IAMStreamConfig::SetFormat, with a version that asks for YUY2
// whenever AIR asks for NV12. AIR calls it on every start of the camera, before connecting it, so the
// same place is used to fix turning the camera off and on again, see prepareGraph().
//
// Only the memory of this process changes, never the OBS files, and other cameras are not touched.

#include <windows.h>
#include <dshow.h>
#include <dvdmedia.h>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <vector>
#include <wrl/client.h>
#include "FlashRuntimeExtensions.h"

using Microsoft::WRL::ComPtr;

namespace {

// {A3FCE0F5-3493-419F-958A-ABA1250EC20B}
const CLSID CLSID_ObsVirtualCamera =
	{0xA3FCE0F5, 0x3493, 0x419F, {0x95, 0x8A, 0xAB, 0xA1, 0x25, 0x0E, 0xC2, 0x0B}};

// positions in the function tables, after the 3 functions of IUnknown
const int SET_FORMAT_SLOT = 3;        // IAMStreamConfig::SetFormat
const int ENUM_MEDIA_TYPES_SLOT = 12; // IPin::EnumMediaTypes

typedef HRESULT(STDMETHODCALLTYPE *SetFormatFn)(IAMStreamConfig *, AM_MEDIA_TYPE *);
typedef HRESULT(STDMETHODCALLTYPE *EnumMediaTypesFn)(IPin *, IEnumMediaTypes **);

SetFormatFn originalSetFormat = nullptr;
EnumMediaTypesFn originalEnumMediaTypes = nullptr;
IPin *airInputPin = nullptr; // AIR's input for the OBS camera, only compared, never used
volatile LONG changedFormats = 0;

// whether the address belongs to a DLL whose file name starts like this
bool isInModule(const void *address, const wchar_t *nameStart)
{
	HMODULE module;
	wchar_t path[MAX_PATH] = {};
	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				static_cast<LPCWSTR>(address), &module) ||
	    !GetModuleFileNameW(module, path, MAX_PATH - 1))
		return false;

	const wchar_t *name = wcsrchr(path, L'\\');
	return _wcsnicmp(name ? name + 1 : path, nameStart, wcslen(nameStart)) == 0;
}

// Replaces an entry in the function table of a COM object, for all objects of its class. Both the table
// and the function must be in the expected DLL, so that another program's hook is left alone.
bool replaceFunction(IUnknown *object, int index, const wchar_t *dll, void *replacement, void **original)
{
	void **slot = *reinterpret_cast<void ***>(object) + index;
	HMODULE module;
	DWORD protection;
	if (!isInModule(slot, dll) || !isInModule(*slot, dll) ||
	    // keep the DLL loaded until the process ends, or the change would be lost
	    !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
				reinterpret_cast<LPCWSTR>(slot), &module) ||
	    !VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &protection))
		return false;

	*original = *slot;
	InterlockedExchangePointer(slot, replacement);
	VirtualProtect(slot, sizeof(void *), protection, &protection);
	return true;
}

ComPtr<IBaseFilter> filterOf(IPin *pin)
{
	PIN_INFO info = {};
	ComPtr<IBaseFilter> filter;
	if (pin && SUCCEEDED(pin->QueryPinInfo(&info)))
		filter.Attach(info.pFilter);
	return filter;
}

// the filter that the first pin in this direction is connected to
ComPtr<IBaseFilter> neighbour(IBaseFilter *filter, PIN_DIRECTION direction)
{
	ComPtr<IEnumPins> pins;
	if (FAILED(filter->EnumPins(&pins)))
		return nullptr;

	ComPtr<IPin> pin;
	while (pins->Next(1, pin.ReleaseAndGetAddressOf(), nullptr) == S_OK) {
		PIN_DIRECTION actual;
		ComPtr<IPin> other;
		if (SUCCEEDED(pin->QueryDirection(&actual)) && actual == direction &&
		    SUCCEEDED(pin->ConnectedTo(&other)) && other)
			return filterOf(other.Get());
	}
	return nullptr;
}

bool isSameObject(IUnknown *a, IUnknown *b)
{
	ComPtr<IUnknown> first, second;
	return a && b && SUCCEEDED(a->QueryInterface(IID_PPV_ARGS(&first))) &&
	       SUCCEEDED(b->QueryInterface(IID_PPV_ARGS(&second))) && first == second;
}

bool isConverter(IBaseFilter *filter)
{
	CLSID id;
	return filter && SUCCEEDED(filter->GetClassID(&id)) &&
	       (id == CLSID_SmartTee || id == CLSID_AVIDec || id == CLSID_Colour);
}

// When the camera is turned off, AIR takes it out of the filter graph, but leaves the Smart Tee and the
// converter behind it in there. They keep the old camera, and its thread, alive. Remove every Smart Tee
// whose camera is no longer in the graph, and the converters after it.
void removeLeftovers(IFilterGraph *graph, const std::vector<ComPtr<IBaseFilter>> &filters)
{
	for (const auto &tee : filters) {
		CLSID id;
		if (FAILED(tee->GetClassID(&id)) || id != CLSID_SmartTee)
			continue;

		ComPtr<IBaseFilter> source = neighbour(tee.Get(), PINDIR_INPUT);
		bool inGraph = !source;
		for (const auto &other : filters)
			inGraph = inGraph || isSameObject(source.Get(), other.Get());
		if (inGraph)
			continue;

		for (ComPtr<IBaseFilter> old = tee; isConverter(old.Get());) {
			ComPtr<IBaseFilter> next = neighbour(old.Get(), PINDIR_OUTPUT);
			if (FAILED(graph->RemoveFilter(old.Get())))
				break;
			old = next;
		}
	}
}

HRESULT STDMETHODCALLTYPE enumMediaTypesHook(IPin *self, IEnumMediaTypes **types)
{
	if (self != airInputPin)
		return originalEnumMediaTypes(self, types);

	// allowed for an input: the other side then offers its own types
	if (types)
		*types = nullptr;
	return E_NOTIMPL;
}

// After the camera was off, AIR's own video input still offers the format of the previous connection,
// with contents that are no longer valid. Windows tries that one first, and AIR ends up unconnected,
// without an error. So let that input offer nothing.
void hideStaleFormat(const std::vector<ComPtr<IBaseFilter>> &filters)
{
	for (const auto &filter : filters) {
		ComPtr<IEnumPins> pins;
		ComPtr<IPin> pin;
		PIN_DIRECTION direction;
		if (!isInModule(*reinterpret_cast<void **>(filter.Get()), L"Adobe AIR.dll") ||
		    FAILED(filter->EnumPins(&pins)) || pins->Next(1, &pin, nullptr) != S_OK ||
		    FAILED(pin->QueryDirection(&direction)) || direction != PINDIR_INPUT)
			continue;

		if (originalEnumMediaTypes ||
		    replaceFunction(pin.Get(), ENUM_MEDIA_TYPES_SLOT, L"Adobe AIR.dll",
				    reinterpret_cast<void *>(&enumMediaTypesHook),
				    reinterpret_cast<void **>(&originalEnumMediaTypes)))
			airInputPin = pin.Get();
		return;
	}
}

// makes the filter graph, which AIR uses again on every start of the camera, ready to be connected
void prepareGraph(IAMStreamConfig *config)
{
	ComPtr<IPin> pin;
	if (FAILED(config->QueryInterface(IID_PPV_ARGS(&pin))))
		return;

	ComPtr<IBaseFilter> camera = filterOf(pin.Get());
	FILTER_STATE state;
	FILTER_INFO info = {};
	if (!camera || FAILED(camera->GetState(0, &state)) || state != State_Stopped ||
	    FAILED(camera->QueryFilterInfo(&info)))
		return;

	ComPtr<IFilterGraph> graph;
	graph.Attach(info.pGraph);
	ComPtr<IEnumFilters> list;
	if (!graph || FAILED(graph->EnumFilters(&list)))
		return;

	std::vector<ComPtr<IBaseFilter>> filters;
	ComPtr<IBaseFilter> filter;
	while (list->Next(1, filter.ReleaseAndGetAddressOf(), nullptr) == S_OK)
		filters.push_back(filter);

	removeLeftovers(graph.Get(), filters);
	hideStaleFormat(filters);
}

HRESULT STDMETHODCALLTYPE setFormatHook(IAMStreamConfig *self, AM_MEDIA_TYPE *type)
{
	prepareGraph(self);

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

const char *install()
{
	if (originalSetFormat)
		return "installed";

	// S_FALSE also has to be balanced; RPC_E_CHANGED_MODE means COM is already running
	HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
	const char *result = "noCamera";

	{
		ComPtr<IBaseFilter> filter;
		ComPtr<IEnumPins> pins;
		if (SUCCEEDED(CoCreateInstance(CLSID_ObsVirtualCamera, nullptr, CLSCTX_INPROC_SERVER,
					       IID_PPV_ARGS(&filter)))) {
			result = "unknownCamera";
			ComPtr<IPin> pin;
			ComPtr<IAMStreamConfig> config;
			if (SUCCEEDED(filter->EnumPins(&pins)) && pins->Next(1, &pin, nullptr) == S_OK &&
			    SUCCEEDED(pin.As(&config)))
				if (replaceFunction(config.Get(), SET_FORMAT_SLOT, L"obs-virtualcam-module",
						    reinterpret_cast<void *>(&setFormatHook),
						    reinterpret_cast<void **>(&originalSetFormat)))
					result = "installed";
		}
	} // releases everything before CoUninitialize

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
