#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <propkey.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <mutex>
#include <unordered_map>
#include "ReportIcons.h"

namespace {
using Microsoft::WRL::ComPtr;

using InstalledApps = std::unordered_map<std::wstring, std::wstring>;

void find_installed_apps(InstalledApps &result)
{
    ComPtr<IShellItem> folder;
    ComPtr<IEnumShellItems> items;
    if (FAILED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&folder))) ||
        FAILED(folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items))))
        return;
    ComPtr<IShellItem> item;
    while (items->Next(1, item.ReleaseAndGetAddressOf(), nullptr) == S_OK) {
        ComPtr<IShellItem2> properties;
        PWSTR value = nullptr;
        if (SUCCEEDED(item.As(&properties)) && SUCCEEDED(properties->GetString(PKEY_AppUserModel_ID, &value)) && value) {
            std::wstring id(value);
            CoTaskMemFree(value);
            const auto separator = id.find(L'!');
            if (separator != std::wstring::npos)
                result.try_emplace(app_identity_key(id.substr(0, separator)), std::move(id));
        }
    }
}

void extract_icon(ReportIconPixels &result, IWICImagingFactory *images, const AppUsage &app,
                  const std::wstring &id, unsigned edge)
{
    if (app_is_ssh(app))
        return;
    ComPtr<IWICBitmap> bitmap;
    if (!id.empty()) {
        ComPtr<IShellItemImageFactory> factory;
        const auto path = L"shell:AppsFolder\\" + id;
        if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&factory)))) {
            HBITMAP icon = nullptr;
            const auto size = static_cast<LONG>(edge);
            if (SUCCEEDED(factory->GetImage(SIZE{size, size}, SIIGBF_ICONONLY, &icon)) && icon) {
                images->CreateBitmapFromHBITMAP(icon, nullptr, WICBitmapUsePremultipliedAlpha, &bitmap);
                DeleteObject(icon);
            }
        }
    }
    if (!bitmap && app_has_custom_icon(app.path)) {
        SHFILEINFOW info{};
        if (SHGetFileInfoW(app.path.c_str(), 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON) && info.hIcon) {
            images->CreateBitmapFromHICON(info.hIcon, &bitmap);
            DestroyIcon(info.hIcon);
        }
    }
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> converter;
    if (!bitmap || FAILED(images->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(bitmap.Get(), edge, edge, WICBitmapInterpolationModeFant)) ||
        FAILED(images->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0, WICBitmapPaletteTypeCustom)))
        return;
    result.pixels.resize(edge * edge * 4);
    if (FAILED(converter->CopyPixels(nullptr, edge * 4, static_cast<UINT>(result.pixels.size()), result.pixels.data()))) {
        result.pixels.clear();
        return;
    }
    unsigned dark = 0, light = 0;
    for (size_t p = 0; p < result.pixels.size(); p += 4) {
        const auto *pixel = &result.pixels[p];
        if (pixel[3] < 128)
            continue;
        if (19 * pixel[0] + 183 * pixel[1] + 54 * pixel[2] < 95 * pixel[3])
            ++dark;
        else
            ++light;
    }
    if ((!light && !dark) || (app_is_chatgpt(app) && !light && dark * 3 >= edge * edge * 2))
        result.pixels.clear();
    result.edge = edge;
    result.dark = dark > 2 * light;
}
}

struct ReportIconLoader::State {
    State(HWND owner, WPARAM generation) : window(owner), token(generation) {}
    HWND window;
    WPARAM token;
    std::mutex lock;
    std::vector<ReportIconPixels> ready;
    InstalledApps installed;
    bool scanned = false;
    bool active = false;

    struct Job {
        std::shared_ptr<State> state;
        std::vector<AppUsage> apps;
        unsigned edge;
    };

    static void CALLBACK run(PTP_CALLBACK_INSTANCE, void *context)
    {
        const std::unique_ptr<Job> job(static_cast<Job *>(context));
        auto &state = *job->state;
        std::vector<ReportIconPixels> results;
        const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
        {
            ComPtr<IWICImagingFactory> images;
            if (com)
                CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&images));
            for (const auto &app : job->apps) {
                auto &result = results.emplace_back();
                result.key = app_identity_key(app.identity);
                if (!images)
                    continue;
                auto id = app.app_id;
                if (id.empty() && app.package) {
                    if (!state.scanned) {
                        find_installed_apps(state.installed);
                        state.scanned = true;
                    }
                    const auto found = state.installed.find(result.key);
                    if (found != state.installed.end())
                        id = found->second;
                }
                extract_icon(result, images.Get(), app, id, job->edge);
            }
        }
        if (com)
            CoUninitialize();
        {
            const std::lock_guard guard(state.lock);
            state.ready = std::move(results);
        }
        PostMessageW(state.window, report_icons_ready, state.token, 0);
    }
};

ReportIconLoader::ReportIconLoader(HWND window)
{
    static WPARAM next_token = 0;
    state = std::make_shared<State>(window, ++next_token);
}

bool ReportIconLoader::load(std::vector<AppUsage> apps, unsigned edge)
{
    if (state->active || apps.empty())
        return false;
    auto job = std::make_unique<State::Job>();
    job->state = state;
    job->apps = std::move(apps);
    job->edge = edge;
    if (!TrySubmitThreadpoolCallback(State::run, job.get(), nullptr))
        return false;
    job.release();
    state->active = true;
    return true;
}

bool ReportIconLoader::busy() const { return state->active; }

std::vector<ReportIconPixels> ReportIconLoader::take(WPARAM sender)
{
    if (sender != state->token)
        return {};
    state->active = false;
    const std::lock_guard guard(state->lock);
    return std::move(state->ready);
}
