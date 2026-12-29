#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shobjidl.h>
#include <shlobj_core.h>
#include <wrl/client.h>
#include "ShowFileDialog.hpp"
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include <filesystem>
#include <string>
#include <string_view>

namespace
{
    using Microsoft::WRL::ComPtr;

    // GLFW has made this thread a COM apartment already. This counts one more use, so the dialog does not depend on that.
    class ComScope
    {
    public:
        ComScope() noexcept;
        ~ComScope();
        ComScope(const ComScope&) = delete;
        ComScope& operator=(const ComScope&) = delete;

    private:
        bool isCounted{ false };
    };

    [[nodiscard]] std::wstring Wide(std::string_view utf8);
    [[nodiscard]] HRESULT Configure(IFileDialog& dialog, FileDialogKind kind, const FileDialogParams& params);
    [[nodiscard]] HRESULT ReadChoice(IFileDialog& dialog, std::filesystem::path& file);
}

FileDialogResult ShowFileDialog(GLFWwindow* owner, FileDialogKind kind, const FileDialogParams& params)
{
    const FileDialogResult failed{ .Status = FileDialogStatus::Failed, .File = {} };
    const ComScope com;
    ComPtr<IFileDialog> dialog;
    const CLSID& type = kind == FileDialogKind::Save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog;

    if (FAILED(CoCreateInstance(type, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))) ||
        FAILED(Configure(*dialog.Get(), kind, params)))
    {
        return failed;
    }

    const HRESULT shown = dialog->Show(glfwGetWin32Window(owner));

    if (shown == HRESULT_FROM_WIN32(ERROR_CANCELLED))
    {
        return FileDialogResult{ .Status = FileDialogStatus::Cancelled, .File = {} };
    }

    FileDialogResult chosen{ .Status = FileDialogStatus::Chosen, .File = {} };

    return SUCCEEDED(shown) && SUCCEEDED(ReadChoice(*dialog.Get(), chosen.File)) ? chosen : failed;
}

namespace
{
    ComScope::ComScope() noexcept :
        isCounted{ SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)) }
    {
    }

    ComScope::~ComScope()
    {
        if (isCounted)
        {
            CoUninitialize();
        }
    }

    std::wstring Wide(std::string_view utf8)
    {
        if (utf8.empty())
        {
            return {};
        }

        const int32_t size = static_cast<int32_t>(utf8.size());
        const int32_t length = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), size, nullptr, 0);

        if (length <= 0)
        {
            return {};
        }

        std::wstring wide(static_cast<size_t>(length), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8.data(), size, wide.data(), length);

        return wide;
    }

    HRESULT Configure(IFileDialog& dialog, FileDialogKind kind, const FileDialogParams& params)
    {
        FILEOPENDIALOGOPTIONS options{};
        HRESULT result = dialog.GetOptions(&options);

        if (FAILED(result))
        {
            return result;
        }

        // FOS_NOCHANGEDIR prevents the dialog from mutating the process working directory.
        options |= FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | FOS_PATHMUSTEXIST;

        if (kind == FileDialogKind::Open)
        {
            options |= FOS_FILEMUSTEXIST;
        }

        result = dialog.SetOptions(options);

        if (FAILED(result))
        {
            return result;
        }

        if (!params.FilterName.empty() && !params.FilterPattern.empty())
        {
            const std::wstring filterName = Wide(params.FilterName);
            const std::wstring filterPattern = Wide(params.FilterPattern);
            const COMDLG_FILTERSPEC filters[]
            {
                COMDLG_FILTERSPEC{ filterName.c_str(), filterPattern.c_str() },
                COMDLG_FILTERSPEC{ L"All files", L"*.*" },
            };
            result = dialog.SetFileTypes(static_cast<UINT>(std::size(filters)), filters);

            if (FAILED(result))
            {
                return result;
            }
        }

        // Best-effort defaults: a missing initial folder must not block opening the dialog.
        if (!params.Title.empty())
        {
            dialog.SetTitle(Wide(params.Title).c_str());
        }

        if (!params.DefaultExtension.empty())
        {
            dialog.SetDefaultExtension(Wide(params.DefaultExtension).c_str());
        }

        if (!params.FileName.empty())
        {
            dialog.SetFileName(params.FileName.c_str());
        }

        if (!params.Folder.empty())
        {
            std::filesystem::path folder = params.Folder;
            folder.make_preferred();
            ComPtr<IShellItem> item;

            if (SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&item))))
            {
                dialog.SetFolder(item.Get());
            }
        }

        return S_OK;
    }

    HRESULT ReadChoice(IFileDialog& dialog, std::filesystem::path& file)
    {
        ComPtr<IShellItem> item;
        HRESULT result = dialog.GetResult(&item);

        if (FAILED(result))
        {
            return result;
        }

        PWSTR name = nullptr;
        result = item->GetDisplayName(SIGDN_FILESYSPATH, &name);

        if (SUCCEEDED(result))
        {
            file = name;
            CoTaskMemFree(name);
        }

        return result;
    }
}
